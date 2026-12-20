// HPD5 sampling for the Juniper XT HDMI connector.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>

namespace fb::juniper {

struct Hotplug {
    bool connected = false, pending = false;
    uint32_t changes = 0, reads = 0;
    uint64_t retry_us = 0;

    // Require two samples for a physical transition. A shorter low pulse
    // still requests an EDID refresh when the line returns high.
    template<class Refresh, class Clear>
    void sample(bool high, uint64_t now, Refresh refresh, Clear clear, bool boot = false) {
        if (boot) connected = high;
        if (high != connected) {
            if (!pending) {
                pending = true;
                return;
            }
            connected = high;
            ++changes;
            clear();
        }
        if (boot || pending) retry_us = now;
        pending = false;
        if (!connected || now < retry_us) return;
        ++reads;
        retry_us = refresh() ? UINT64_MAX : now + 2000000;
    }
};

} // namespace fb::juniper
