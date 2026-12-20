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

    // The shared parser handles CTA detailed timings but skips video blocks.
    if (length < 256) return out;
    const auto* cta = buf + 128;
    const unsigned end = cta[2];
    if (cta[0] != 2 || cta[1] < 3 || end < 4 || end > 127) return out;
    for (unsigned i = 4; i < end;) {
        const auto header = cta[i++];
        const unsigned next = i + (header & 31);
        if (next > end) break;
        if ((header >> 5) == 2) {
            for (; i < next; ++i) {
                // Only VICs 1..64 can carry the native flag in bit 7.
                const unsigned vic = cta[i] & 127;
                if (!vic || vic > 64) continue;
                for (const auto& p : Edid::profiles)
                    if (vic == p.vic) add(p.width, p.height, cta[i] & 128);
            }
        }
        i = next;
    }
    return out;
}

} // namespace fb::juniper
