// ARM PrimeCell PL011 UART console helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace hal::pl011 {

inline constexpr uint32_t kDr     = 0x00u;
inline constexpr uint32_t kFr     = 0x18u;
inline constexpr uint32_t kIbrd   = 0x24u;
inline constexpr uint32_t kFbrd   = 0x28u;
inline constexpr uint32_t kLcrh   = 0x2Cu;
inline constexpr uint32_t kCr     = 0x30u;
inline constexpr uint32_t kIcr    = 0x44u;
inline constexpr uint32_t kFrTxff = 1u << 5;

inline void init(uintptr_t base, uint32_t ibrd, uint32_t fbrd) {
    auto w32 = [](uintptr_t a, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(a) = v; };
    w32(base + kCr, 0u);       // Disable UART
    w32(base + kIcr, 0x7FFu);  // Clear all interrupts
    w32(base + kIbrd, ibrd);
    w32(base + kFbrd, fbrd);
    w32(base + kLcrh, 0x70u);  // 8N1 + FIFO enable
    w32(base + kCr, 0x301u);   // UARTEN | TXE | RXE
}

inline void putc_raw(uintptr_t base, char c) {
    auto r32 = [](uintptr_t a) { return *reinterpret_cast<const volatile uint32_t*>(a); };
    auto w32 = [](uintptr_t a, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(a) = v; };
    while ((r32(base + kFr) & kFrTxff) != 0u) {}
    w32(base + kDr, static_cast<uint32_t>(static_cast<uint8_t>(c)));
}

inline void write(uintptr_t base, const char* s, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (s[i] == '\n') putc_raw(base, '\r');
        putc_raw(base, s[i]);
    }
}

} // namespace hal::pl011
