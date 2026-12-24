// Apple Silicon S5L UART (apple,s5l-uart) MMIO console and IRQ helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"

namespace hal::apple_s5l {

// Register offsets (32-bit little-endian MMIO)
inline constexpr uint32_t kUlcon    = 0x00u; // Line control
inline constexpr uint32_t kUcon     = 0x04u; // Control
inline constexpr uint32_t kUfcon    = 0x08u; // FIFO control
inline constexpr uint32_t kUtrstat  = 0x10u; // TX/RX status and W1C IRQ flags
inline constexpr uint32_t kUfstat   = 0x18u; // FIFO status
inline constexpr uint32_t kUtxh     = 0x20u; // Transmit holding register
inline constexpr uint32_t kUrxh     = 0x24u; // Receive holding register
inline constexpr uint32_t kUbrdiv   = 0x28u; // Baud rate integer divisor
inline constexpr uint32_t kUfracval = 0x2Cu; // Baud rate fractional divisor (1/16ths)

// ULCON bits
inline constexpr uint32_t kUlconWord8 = 0x03u; // 8-bit data, 1 stop, no parity

// UCON bits
inline constexpr uint32_t kUconRxMode        = 1u << 0;  // RX interrupt/polling mode
inline constexpr uint32_t kUconTxMode        = 1u << 2;  // TX interrupt/polling mode
inline constexpr uint32_t kUconRxTimeoutEn   = 1u << 7;  // RX FIFO timeout enable
inline constexpr uint32_t kUconRxIrqEn       = 1u << 12; // RX threshold interrupt enable
inline constexpr uint32_t kUconTxIrqEn       = 1u << 13; // TX threshold interrupt enable
inline constexpr uint32_t kUconRxTimeoutIrq  = 1u << 14; // RX timeout interrupt enable

// UFCON bits
inline constexpr uint32_t kUfconFifoEn  = 1u << 0;
inline constexpr uint32_t kUfconRxReset = 1u << 1;
inline constexpr uint32_t kUfconTxReset = 1u << 2;

// UTRSTAT bits
inline constexpr uint32_t kUtrstatRxReady      = 1u << 0;
inline constexpr uint32_t kUtrstatTxEmpty      = 1u << 1;
inline constexpr uint32_t kUtrstatTxShiftEmpty = 1u << 2;
inline constexpr uint32_t kUtrstatRxIrq        = 1u << 4;
inline constexpr uint32_t kUtrstatTxIrq        = 1u << 5;
inline constexpr uint32_t kUtrstatRxTimeoutIrq = 1u << 6;
inline constexpr uint32_t kUtrstatIrqMask      = kUtrstatRxIrq | kUtrstatTxIrq | kUtrstatRxTimeoutIrq;

// UFSTAT bits
inline constexpr uint32_t kUfstatRxCountMask = 0x0Fu;
inline constexpr uint32_t kUfstatTxCountMask = 0xF0u;
inline constexpr uint32_t kUfstatRxFull      = 1u << 8;
inline constexpr uint32_t kUfstatTxFull      = 1u << 9;

inline uint32_t rd32(uintptr_t addr) {
    return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(addr));
}

inline void wr32(uintptr_t addr, uint32_t val) {
    *reinterpret_cast<volatile uint32_t*>(addr) = abi::cpu_to_le32(val);
}

// Compute UBRDIV and UFRACVAL for 16x oversampling from clock rate and baud rate.
inline void calc_baud_div(uint32_t clk_hz, uint32_t baud, uint32_t& out_brdiv, uint32_t& out_frac) {
    if (clk_hz == 0u || baud == 0u) {
        out_brdiv = 0u;
        out_frac = 0u;
        return;
    }
    const uint64_t div16 = (static_cast<uint64_t>(clk_hz) + (baud / 2u)) / baud;
    if (div16 < 16u) {
        out_brdiv = 0u;
        out_frac = 0u;
        return;
    }
    out_brdiv = static_cast<uint32_t>((div16 / 16u) - 1u);
    out_frac = static_cast<uint32_t>(div16 & 0xFu);
}

inline void init(uintptr_t base, uint32_t clk_hz, uint32_t baud) {
    if (!base) return;
    wr32(base + kUcon, 0u);
    wr32(base + kUlcon, kUlconWord8);
    wr32(base + kUfcon, kUfconRxReset | kUfconTxReset);

    if (clk_hz != 0u && baud != 0u) {
        uint32_t brdiv = 0u, frac = 0u;
        calc_baud_div(clk_hz, baud, brdiv, frac);
        wr32(base + kUbrdiv, brdiv);
        wr32(base + kUfracval, frac);
    }

    wr32(base + kUfcon, kUfconFifoEn);
    wr32(base + kUcon, kUconRxMode | kUconTxMode);
    wr32(base + kUtrstat, kUtrstatIrqMask);
}

inline bool tx_ready(uintptr_t base) {
    if ((rd32(base + kUfcon) & kUfconFifoEn) != 0u) {
        return (rd32(base + kUfstat) & kUfstatTxFull) == 0u;
    }
    return (rd32(base + kUtrstat) & kUtrstatTxEmpty) != 0u;
}

inline void putc(uintptr_t base, char c) {
    if (!base) return;
    for (uint32_t retry = 0; retry < 100000u; ++retry) {
        if (tx_ready(base)) {
            wr32(base + kUtxh, static_cast<uint32_t>(static_cast<uint8_t>(c)));
            return;
        }
    }
}

inline bool rx_ready(uintptr_t base) {
    if ((rd32(base + kUfstat) & (kUfstatRxCountMask | kUfstatRxFull)) != 0u) return true;
    return (rd32(base + kUtrstat) & kUtrstatRxReady) != 0u;
}

inline bool getc_nonblock(uintptr_t base, char* out) {
    if (!base || !rx_ready(base)) return false;
    const char ch = static_cast<char>(rd32(base + kUrxh) & 0xFFu);
    if (out) *out = ch;
    return true;
}

inline void enable_rx_irq(uintptr_t base) {
    if (!base) return;
    const uint32_t ucon = rd32(base + kUcon);
    wr32(base + kUcon, ucon | kUconRxMode | kUconRxTimeoutEn | kUconRxIrqEn | kUconRxTimeoutIrq);
}

inline uint32_t ack_irq(uintptr_t base) {
    if (!base) return 0u;
    const uint32_t pending = rd32(base + kUtrstat) & kUtrstatIrqMask;
    if (pending != 0u) wr32(base + kUtrstat, pending);
    return pending;
}

inline void write(uintptr_t base, const char* s, size_t n) {
    if (!base || !s) return;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] == '\n') putc(base, '\r');
        putc(base, s[i]);
    }
}

} // namespace hal::apple_s5l
