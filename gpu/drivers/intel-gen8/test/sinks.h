// Host test model of display sinks: EDID behind the GMBUS pins
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <map>
#include <stdint.h>
#include <vector>

namespace gen8_test {

// EDID with `ext` extension blocks; byte 8 + block numbers every block
inline std::vector<uint8_t> make_edid(uint32_t ext, uint8_t tag) {
    std::vector<uint8_t> e(128u * (1 + ext), 0);
    static constexpr uint8_t kHeader[] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
    for (uint32_t i = 0; i < 8; ++i) e[i] = kHeader[i];
    e[126] = static_cast<uint8_t>(ext);
    for (uint32_t b = 0; b <= ext; ++b) e[128 * b + 8 + (b ? 0 : 2)] = static_cast<uint8_t>(tag + b);
    return e;
}

// GMBUS0-3 at gm0 (vol 2c GMBUS0-GMBUS3): index reads at 0x50, segment pointer writes at 0x30
struct Sinks {
    static constexpr uint32_t kHwRdy = 1u << 11, kSatoer = 1u << 10, kActive = 1u << 9, kWaitPhase = 1u << 14;
    uint32_t gm0 = 0xc5100;
    std::map<uint32_t, std::vector<uint8_t>> ddc; // EDID by GMBUS pin
    uint32_t pin = 0, status = 0, seg = 0, ptr = 0, remaining = 0, data = 0;
    bool active = false;
    uint32_t reads = 0; // index reads started

    const std::vector<uint8_t>* sink() const {
        const auto it = ddc.find(pin);
        return it == ddc.end() ? nullptr : &it->second;
    }

    bool read(uint32_t r, uint32_t& v) {
        if (r == gm0 + 8) return v = status | (active ? kActive : 0), true;
        if (r != gm0 + 12) return false;
        v = 0;
        const std::vector<uint8_t>* s = sink();
        for (uint32_t b = 0; b < 4 && remaining; ++b, --remaining) {
            const uint32_t at = seg * 256 + ptr++;
            v |= uint32_t{s && at < s->size() ? (*s)[at] : uint8_t{0xff}} << (8 * b);
        }
        if (!remaining) status = (status & ~kHwRdy) | kWaitPhase;
        return true;
    }

    void written(uint32_t r, uint32_t v) {
        if (r == gm0) pin = v & 0x1f;
        else if (r == gm0 + 12) data = v;
        else if (r == gm0 + 4) gmbus1(v);
    }

    void gmbus1(uint32_t v) {
        if (v & 1u << 31) return void((status = 0, active = false)); // SW_CLR_INT
        if (!(v & 1u << 30)) return;
        const uint32_t cycle = v >> 25 & 7, addr = v >> 1 & 0x7f, count = v >> 16 & 0x1ff;
        if (cycle & 4) return void((active = false, status = 0, seg = 0)); // STOP
        active = true;
        if (!sink() || (addr != 0x50 && addr != 0x30) || ((v & 1) && addr != 0x50)) return void(status = kSatoer);
        if (v & 1) {
            if (cycle & 2) ptr = v >> 8 & 0xff; // INDEX cycle
            remaining = count, ++reads;
            status = count ? kHwRdy : kWaitPhase;
        } else {
            (addr == 0x30 ? seg : ptr) = data & 0xff;
            status = kHwRdy | kWaitPhase;
        }
    }
};

} // namespace gen8_test
