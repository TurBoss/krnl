// ISA Yamaha YM3812 (OPL2) / YMF262 (OPL3) AdLib & Sound Blaster FM synth driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/snd_drv.h"
#include "hw/opl3.h"
#include "common/klog.h"

namespace snd {
namespace {

#if defined(__i386__) || defined(__x86_64__)

inline uint8_t inb(uint16_t port) {
    uint8_t v = 0;
    asm volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

inline void outb(uint16_t port, uint8_t val) {
    asm volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

inline void io_delay_us(uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) (void)inb(0x80u);
}

struct Opl3Port : Opl3Dev {
    void write(uint8_t bank, uint8_t reg, uint8_t val) const {
        const uint16_t port = static_cast<uint16_t>(io_base + (bank ? 2u : 0u));
        outb(port, reg);
        io_delay_us(is_opl3 ? 2u : 6u); // >= 3.3 us for OPL2
        outb(static_cast<uint16_t>(port + 1u), val);
        io_delay_us(is_opl3 ? 2u : 24u); // >= 23 us for OPL2
    }
};

using namespace hw;

Opl3Port g_opl{};

bool detect_opl_at(uint16_t base, bool& is_opl3) {
    auto wr = [&](uint8_t reg, uint8_t val) {
        outb(base, reg);
        io_delay_us(6u);
        outb(static_cast<uint16_t>(base + 1u), val);
        io_delay_us(24u);
    };

    wr(kOplTimerControl, kOplTimer1Mask | kOplTimer2Mask); // stops both
    wr(kOplTimerControl, kOplTimerReset);
    const uint8_t s1 = inb(base);
    constexpr uint8_t kFlags = kOplStatusIrq | kOplStatusTimer1 | kOplStatusTimer2;
    if (s1 & kFlags) return false;

    wr(kOplTimer1, 0xFFu); // ends after a step
    wr(kOplTimerControl, kOplTimer1Start | kOplTimer2Mask);
    io_delay_us(120u);
    const uint8_t s2 = inb(base);

    wr(kOplTimerControl, kOplTimer1Mask | kOplTimer2Mask); // stops both
    wr(kOplTimerControl, kOplTimerReset);

    if ((s2 & kFlags) != (kOplStatusIrq | kOplStatusTimer1)) return false;
    is_opl3 = ((s1 & 0x06u) == 0x00u);
    return true;
}

#endif

} // namespace

Opl3Dev* probe_opl3_isa(abi::IoRing& ring) {
#if defined(__i386__) || defined(__x86_64__)
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0, 0, 0, 5, 235)) != 0) {
        return nullptr;
    }

    constexpr uint16_t kPorts[] = {hw::kAdLibBase, 0x220u, 0x240u};
    for (uint16_t port : kPorts) {
        bool is_opl3 = false;
        if (detect_opl_at(port, is_opl3)) {
            g_opl.name = is_opl3 ? "opl3-ymf262" : "opl2-ym3812";
            g_opl.is_opl3 = is_opl3, g_opl.io_base = port;
            g_opl.write_reg = [](Opl3Dev* self, uint8_t bank, uint8_t reg, uint8_t val) { static_cast<Opl3Port*>(self)->write(bank, reg, val); };

            usr::KlogLine(ring).s("[opl3] detected ").s(g_opl.name).s(" io=0x").x(port);
            return &g_opl;
        }
    }
    return nullptr;
#else
    (void)ring;
    return nullptr;
#endif
}

} // namespace snd
