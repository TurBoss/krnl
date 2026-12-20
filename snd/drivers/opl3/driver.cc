// ISA Yamaha YM3812 (OPL2) / YMF262 (OPL3) AdLib & Sound Blaster FM synth driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/snd_drv.h"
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

// Operator slot offsets for the 9 melodic channels per bank (modulator, carrier).
constexpr uint8_t kModOff[9] = {0x00, 0x01, 0x02, 0x08, 0x09, 0x0A, 0x10, 0x11, 0x12};
constexpr uint8_t kCarOff[9] = {0x03, 0x04, 0x05, 0x0B, 0x0C, 0x0D, 0x13, 0x14, 0x15};

struct Opl3State {
    Opl3Dev  base{};
    uint16_t io_base = 0;
    uint32_t voices_on = 0;

    void write_reg(uint8_t bank, uint8_t reg, uint8_t val) const {
        if (!io_base) return;
        const uint16_t addr_port = static_cast<uint16_t>(io_base + (bank ? 2u : 0u));
        const uint16_t data_port = static_cast<uint16_t>(addr_port + 1u);
        outb(addr_port, reg);
        io_delay_us(base.is_opl3 ? 2u : 6u); // >= 3.3 us for OPL2
        outb(data_port, val);
        io_delay_us(base.is_opl3 ? 2u : 24u); // >= 23 us for OPL2
    }

    void reset() {
        voices_on = 0;
        // Silence all 9 channels in bank 0 (and bank 1 on OPL3).
        const uint8_t banks = base.is_opl3 ? 2u : 1u;
        for (uint8_t b = 0; b < banks; ++b) {
            for (uint16_t r = 0x20u; r <= 0xF5u; ++r) {
                write_reg(b, static_cast<uint8_t>(r), 0x00u);
            }
        }
        write_reg(0u, 0x01u, 0x20u); // Enable waveform select (WSE)
        write_reg(0u, 0x04u, 0x60u); // Mask timers
        write_reg(0u, 0x04u, 0x80u); // Reset IRQ
        if (base.is_opl3) {
            write_reg(1u, 0x05u, 0x01u); // Enable OPL3 NEW mode
            write_reg(1u, 0x04u, 0x00u); // 2-op mode on all 18 channels
        }
    }

    void play_note(uint8_t ch, uint32_t freq_hz, bool key_on) {
        const uint8_t max_ch = base.is_opl3 ? 18u : 9u;
        if (ch >= max_ch) ch = static_cast<uint8_t>(ch % max_ch);
        const uint8_t bank = (ch >= 9u) ? 1u : 0u;
        const uint8_t local = static_cast<uint8_t>(ch % 9u);

        if (!key_on || freq_hz == 0u) {
            write_reg(bank, static_cast<uint8_t>(0xB0u + local), 0x00u);
            voices_on &= ~(1u << ch);
            return;
        }

        // Load a clean electric-piano 2-operator FM patch on this channel.
        const uint8_t mod = kModOff[local];
        const uint8_t car = kCarOff[local];
        write_reg(bank, static_cast<uint8_t>(0x20u + mod), 0x01u); // MULT=1
        write_reg(bank, static_cast<uint8_t>(0x40u + mod), 0x10u); // Modulator level
        write_reg(bank, static_cast<uint8_t>(0x60u + mod), 0xF0u); // Fast attack
        write_reg(bank, static_cast<uint8_t>(0x80u + mod), 0x77u); // Sustain/release
        write_reg(bank, static_cast<uint8_t>(0xE0u + mod), 0x00u); // Sine

        write_reg(bank, static_cast<uint8_t>(0x20u + car), 0x01u); // MULT=1
        write_reg(bank, static_cast<uint8_t>(0x40u + car), 0x00u); // Full carrier volume
        write_reg(bank, static_cast<uint8_t>(0x60u + car), 0xF2u); // Attack/decay
        write_reg(bank, static_cast<uint8_t>(0x80u + car), 0x77u); // Sustain/release
        write_reg(bank, static_cast<uint8_t>(0xE0u + car), 0x00u); // Sine

        // Feedback + stereo output (L+R enabled on OPL3: bits 5:4 = 0x30).
        write_reg(bank, static_cast<uint8_t>(0xC0u + local), base.is_opl3 ? 0x30u : 0x00u);

        // Compute Yamaha OPL F-Number and Block (f_out = fnum * 49716 / 2^(20 - block)).
        uint32_t block = 4u;
        uint32_t fnum = 0u;
        for (block = 0u; block < 7u; ++block) {
            const uint64_t num = (static_cast<uint64_t>(freq_hz) << (20u - block)) / 49716ULL;
            if (num <= 1023ULL) {
                fnum = static_cast<uint32_t>(num);
                break;
            }
        }
        if (fnum == 0u) fnum = 1023u;

        write_reg(bank, static_cast<uint8_t>(0xA0u + local), static_cast<uint8_t>(fnum & 0xFFu));
        const uint8_t b0 = static_cast<uint8_t>(0x20u | ((block & 7u) << 2) | ((fnum >> 8) & 3u));
        write_reg(bank, static_cast<uint8_t>(0xB0u + local), b0);
        voices_on |= (1u << ch);
    }
};

Opl3State g_opl{};

void opl_write_reg(Opl3Dev*, uint8_t bank, uint8_t reg, uint8_t val) {
    g_opl.write_reg(bank, reg, val);
}

void opl_note(Opl3Dev*, uint8_t ch, uint32_t freq_hz, bool key_on) {
    g_opl.play_note(ch, freq_hz, key_on);
}

void opl_reset(Opl3Dev*) {
    g_opl.reset();
}

bool detect_opl_at(uint16_t base, bool& is_opl3) {
    auto wr = [&](uint8_t reg, uint8_t val) {
        outb(base, reg);
        io_delay_us(6u);
        outb(static_cast<uint16_t>(base + 1u), val);
        io_delay_us(24u);
    };

    wr(0x04u, 0x60u); // Reset both timers
    wr(0x04u, 0x80u); // Reset IRQ flag
    const uint8_t s1 = inb(base);
    if ((s1 & 0xE0u) != 0x00u) return false;

    wr(0x02u, 0xFFu); // Timer 1 = 0xFF (overflows in ~80 us)
    wr(0x04u, 0x21u); // Unmask & start Timer 1
    io_delay_us(120u);
    const uint8_t s2 = inb(base);

    wr(0x04u, 0x60u); // Reset both timers
    wr(0x04u, 0x80u); // Reset IRQ flag

    if ((s2 & 0xE0u) != 0xC0u) return false;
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

    constexpr uint16_t kPorts[] = {0x388u, 0x220u, 0x240u};
    for (uint16_t port : kPorts) {
        bool is_opl3 = false;
        if (detect_opl_at(port, is_opl3)) {
            g_opl = Opl3State{};
            g_opl.io_base = port;
            g_opl.base.name = is_opl3 ? "opl3-ymf262" : "opl2-ym3812";
            g_opl.base.hw_present = true;
            g_opl.base.is_opl3 = is_opl3;
            g_opl.base.io_base = port;
            g_opl.base.channels = is_opl3 ? 18u : 9u;
            g_opl.base.write_reg = opl_write_reg;
            g_opl.base.note = opl_note;
            g_opl.base.reset = opl_reset;
            g_opl.reset();

            usr::KlogLine(ring).s("[opl3] detected ").s(g_opl.base.name)
                .s(" io=0x").x(port).s(" ch=").u(g_opl.base.channels);
            return &g_opl.base;
        }
    }
    return nullptr;
#else
    (void)ring;
    return nullptr;
#endif
}

} // namespace snd
