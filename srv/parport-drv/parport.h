// PC Parallel Port (IEEE 1284 SPP LPT1/LPT2/LPT3) driver for /dev/lp0
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace parport {

// Standard PC Parallel Port register offsets from base (0x378 / 0x278 / 0x3BC)
constexpr uint16_t kRegData = 0u; // R/W: 8-bit data lines (D0..D7)
constexpr uint16_t kRegStat = 1u; // RO:  bit 3=nERROR, 4=SELECT, 5=PAPEROUT, 6=nACK, 7=nBUSY
constexpr uint16_t kRegCtrl = 2u; // R/W: bit 0=STROBE, 1=AUTOLF, 2=nINIT, 3=SELECT_IN, 4=IRQ_EN

constexpr uint8_t kStatError    = 1u << 3; // 0 = error active
constexpr uint8_t kStatSelect   = 1u << 4; // 1 = printer online/selected
constexpr uint8_t kStatPaperOut = 1u << 5; // 1 = out of paper
constexpr uint8_t kStatAck      = 1u << 6; // 0 = acknowledge pulse
constexpr uint8_t kStatNotBusy  = 1u << 7; // 1 = ready (not busy)

constexpr uint8_t kCtrlStrobe   = 1u << 0;
constexpr uint8_t kCtrlInit     = 1u << 2; // 1 = normal, 0 = reset printer
constexpr uint8_t kCtrlSelectIn = 1u << 3;

struct ParPort {
    uint16_t io_base  = 0u;
    bool     present  = false;
    uint32_t tx_bytes = 0u;
    uint32_t timeouts = 0u;
};

#if defined(__i386__) || defined(__x86_64__)
inline void outb(uint16_t port, uint8_t val) {
    asm volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}
inline uint8_t inb(uint16_t port) {
    uint8_t val = 0;
    asm volatile("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}
inline void io_delay() {
    (void)inb(0x80u);
}
#else
inline void outb(uint16_t, uint8_t) {}
inline uint8_t inb(uint16_t) { return 0xFFu; }
inline void io_delay() {}
#endif

inline void reset(ParPort& pp) {
    if (!pp.present) return;
    // Pulse nINIT low then return to idle (nINIT=1, SELECT_IN=1, STROBE=0).
    outb(static_cast<uint16_t>(pp.io_base + kRegCtrl), kCtrlSelectIn);
    for (int i = 0; i < 64; ++i) io_delay();
    outb(static_cast<uint16_t>(pp.io_base + kRegCtrl), kCtrlInit | kCtrlSelectIn);
    for (int i = 0; i < 64; ++i) io_delay();
}

inline bool probe(ParPort& pp) {
    pp = ParPort{};
#if defined(__i386__) || defined(__x86_64__)
    static constexpr uint16_t kPorts[3] = {0x378u, 0x278u, 0x3BCu};
    for (uint16_t base : kPorts) {
        // Ensure forward mode (clear bit 5 bidirectional) and write/readback data register.
        outb(static_cast<uint16_t>(base + kRegCtrl), kCtrlInit | kCtrlSelectIn);
        outb(static_cast<uint16_t>(base + kRegData), 0xAAu);
        io_delay();
        const uint8_t r1 = inb(static_cast<uint16_t>(base + kRegData));
        outb(static_cast<uint16_t>(base + kRegData), 0x55u);
        io_delay();
        const uint8_t r2 = inb(static_cast<uint16_t>(base + kRegData));
        if (r1 == 0xAAu && r2 == 0x55u) {
            outb(static_cast<uint16_t>(base + kRegData), 0x00u);
            pp.io_base = base;
            pp.present = true;
            return true;
        }
    }
#endif
    return false;
}

inline uint8_t status(const ParPort& pp) {
    if (!pp.present) return 0u;
    return inb(static_cast<uint16_t>(pp.io_base + kRegStat));
}

inline void write_raw(ParPort& pp, uint8_t val) {
    if (!pp.present) return;
    outb(static_cast<uint16_t>(pp.io_base + kRegData), val);
    ++pp.tx_bytes;
}

inline size_t write_spp(ParPort& pp, const uint8_t* data, size_t len) {
    if (!pp.present || !data || len == 0u) return 0u;
    size_t sent = 0u;
    for (size_t i = 0; i < len; ++i) {
        bool ready = false;
        for (uint32_t spin = 0; spin < 50000u; ++spin) {
            if ((inb(static_cast<uint16_t>(pp.io_base + kRegStat)) & kStatNotBusy) != 0u) {
                ready = true;
                break;
            }
            io_delay();
        }
        if (!ready) {
            ++pp.timeouts;
            break;
        }
        outb(static_cast<uint16_t>(pp.io_base + kRegData), data[i]);
        io_delay();
        outb(static_cast<uint16_t>(pp.io_base + kRegCtrl), kCtrlInit | kCtrlSelectIn | kCtrlStrobe);
        io_delay();
        io_delay();
        outb(static_cast<uint16_t>(pp.io_base + kRegCtrl), kCtrlInit | kCtrlSelectIn);
        io_delay();
        ++pp.tx_bytes;
        ++sent;
    }
    return sent;
}

} // namespace parport
