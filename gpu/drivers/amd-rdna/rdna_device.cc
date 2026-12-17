// RDNA MMIO polling
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-rdna/rdna_device.h"

namespace fb::rdna {

bool Device::wait(uint32_t dw, uint32_t mask, uint32_t value, uint32_t timeout_us) const {
    const auto match = [&]() { return (read(dw) & mask) == value; };
    if (match()) return true;
    const uint64_t start = usr::clock_us(*ring);
    // Also bound the number of iterations in case the clock is unavailable.
    for (uint32_t i = 0; i < timeout_us; ++i) {
        for (unsigned n = 0; n < 16; ++n)
            if (match()) return true;
        if (usr::clock_us(*ring) - start >= timeout_us) break;
    }
    return match();
}

void Device::delay(uint32_t us) const {
    if (us >= 1000) usr::sleep_ms(*ring, us / 1000);
    us %= 1000;
    if (!us) return;
    const uint64_t start = usr::clock_us(*ring);
    for (uint32_t i = 0; i < us && usr::clock_us(*ring) - start < us; ++i)
        spin_delay(128);
}

} // namespace fb::rdna
