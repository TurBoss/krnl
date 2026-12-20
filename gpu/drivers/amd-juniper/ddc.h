// Juniper XT HDMI DDC on AtomBIOS 113-110419-001.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "drivers/common/edid.h"

namespace fb::juniper {

// Connector object 0x310c uses I2C record 0x90, GPIO_I2C_Info entry 0.
// HPD5 is paired with DDC1, not DDC5. Caller maps through DC_GPIO_DDC1_Y.
// buf holds the base and first extension block. No segment pointer is needed.
template<class Read, class Write, class Delay>
unsigned read_edid(Read read, Write write, Delay delay_us, uint8_t* buf) {
    if (!buf || read(0x4000) != 0x68ba1002 || read(0x402c) != 0x23121787) return 0;
    constexpr uint32_t mask = 0x6430, a = 0x6434, en = 0x6438, y = 0x643c;
    constexpr uint32_t scl = 1, sda = 1 << 8, pins = scl | sda, aux = 1 << 16;
    const uint32_t old_mask = read(mask), old_a = read(a), old_en = read(en);
    if (old_mask == UINT32_MAX || old_a == UINT32_MAX || old_en == UINT32_MAX ||
        (old_mask & old_en & pins)) return 0;

    // Release before selecting GPIO, then use only output-enable for open drain.
    auto put = [&](uint32_t reg, uint32_t value) {
        write(reg, value);
        (void)read(reg);
    };
    put(en, old_en & ~pins);
    put(a, old_a & ~pins);
    put(mask, (old_mask & ~aux) | pins);
    delay_us(10);
    struct Port {
        Read& get;
        decltype(put)& set;
        uint32_t released;
    } port{read, put, old_en & ~pins};
    constexpr i2c::BitBangOps ops{
        [](void* p, bool data, bool clock) {
            auto& d = *static_cast<Port*>(p);
            d.set(en, d.released | (data ? 0u : sda) | (clock ? 0u : scl));
        },
        [](void* p) { return (static_cast<Port*>(p)->get(y) & sda) != 0; },
        [](void* p) { return (static_cast<Port*>(p)->get(y) & scl) != 0; },
    };
    i2c::BitBang bus{};
    edid_ddc_init(bus, &ops, &port, "Juniper HDMI");
    auto block = [&](unsigned off) {
        constexpr uint8_t header[] = {0, 255, 255, 255, 255, 255, 255, 0};
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            if (i2c::read_reg_block(bus.ad, kEdidI2cAddr, off, buf + off, 128) != 128) continue;
            if (!off && __builtin_memcmp(buf, header, sizeof header)) continue;
            uint8_t sum = 0;
            for (unsigned i = 0; i < 128; ++i) sum += buf[off + i];
            if (!sum) return true;
        }
        return false;
    };
    unsigned bytes = 0;
    if ((read(mask) & (aux | pins)) == pins && !(read(a) & pins) && !(read(en) & pins) && block(0))
        bytes = buf[126] && block(128) ? 256 : 128;

    put(en, old_en & ~pins);
    put(mask, old_mask);
    put(a, old_a);
    put(en, old_en);
    return bytes;
}

} // namespace fb::juniper
