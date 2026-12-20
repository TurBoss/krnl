// Juniper's progressive 60 Hz scanout profiles and CTA video descriptors.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "drivers/common/mode.h"
#include "timings.h"

namespace fb::juniper {

struct Edid {
    bool valid = false;
    unsigned bytes = 0;
    uint32_t preferred_width = 0, preferred_height = 0;
    uint32_t advertised = 0;

    struct Profile { uint16_t width, height; uint8_t vic; };
    // Only these three profiles have a CTA short video descriptor.
    static constexpr Profile profiles[] = {
        {640, 480, 1},
        {1280, 720, 4}, {1920, 1080, 16},
    };

    static constexpr uint32_t bit(uint32_t w, uint32_t h) {
        unsigned index = 0;
        static_assert(sizeof(kTimings) / sizeof(kTimings[0]) <= 32);
        for (const auto& t : kTimings) {
            const auto& p = t.mode;
            if (w == p.width && h == p.height) return 1u << index;
            ++index;
        }
        return 0;
    }

    bool supports(uint32_t w, uint32_t h) const { return (advertised & bit(w, h)) != 0; }
};

inline Edid parse_edid(const uint8_t* buf, unsigned bytes) {
    if (!buf || bytes < 128) return {};
    // DDC reads at most one extension. Preserve a good base block when
    // the second read was truncated or the sink supplied a bad checksum.
    unsigned length = 128;
    if (buf[126] && bytes >= 256) {
        uint8_t sum = 0;
        for (unsigned i = 128; i < 256; ++i) sum += buf[i];
        if (!sum) length = 256;
    }
    modes::EdidInfo info;
    if (!modes::edid_parse(buf, length, info) || !info.digital) return {};
    Edid out{};
    out.valid = true;
    out.bytes = length;
    auto add = [&](uint32_t w, uint32_t h, bool preferred) {
        out.advertised |= Edid::bit(w, h);
        if (preferred && !out.preferred_width) {
            out.preferred_width = w;
            out.preferred_height = h;
        }
    };
    for (size_t i = 0; i < info.modes.size(); ++i) {
        const auto& m = info.modes[i];
        if (modes::mode_refresh(m) == 60) add(m.hdisplay, m.vdisplay, m.preferred);
    }
    return out;
}

} // namespace fb::juniper
