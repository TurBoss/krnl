// Shared freestanding bit-banged I2C bus utility for GPU DDC/EDID and peripheral drivers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace fb {

// Hardware-specific bit-bang GPIO callbacks for an I2C bus (e.g., DDC2B on VGA/DVI/HDMI).
// `set_lines(ctx, sda_hi, scl_hi)`: release line (open-drain high) when true, drive low when false.
// `get_sda(ctx)`: sample current SDA line level (true = high, false = low).
// `delay(ctx)`: optional half-bit delay (~5 us for 100 kHz standard-mode I2C).
struct I2cBitBangBus {
    void* ctx = nullptr;
    void (*set_lines)(void* ctx, bool sda_hi, bool scl_hi) = nullptr;
    bool (*get_sda)(void* ctx) = nullptr;
    void (*delay)(void* ctx) = nullptr;
};

inline void i2c_delay(const I2cBitBangBus& bus) {
    if (bus.delay) {
        bus.delay(bus.ctx);
    } else {
        for (uint32_t i = 0; i < 400u; ++i) asm volatile("" ::: "memory");
    }
}

inline void i2c_set(const I2cBitBangBus& bus, bool sda_hi, bool scl_hi) {
    bus.set_lines(bus.ctx, sda_hi, scl_hi);
    i2c_delay(bus);
}

inline void i2c_start(const I2cBitBangBus& bus) {
    i2c_set(bus, true, true);
    i2c_set(bus, false, true);
    i2c_set(bus, false, false);
}

inline void i2c_stop(const I2cBitBangBus& bus) {
    i2c_set(bus, false, false);
    i2c_set(bus, false, true);
    i2c_set(bus, true, true);
}

inline bool i2c_write_byte(const I2cBitBangBus& bus, uint8_t byte) {
    for (int i = 7; i >= 0; --i) {
        const bool bit = ((byte >> i) & 1u) != 0u;
        i2c_set(bus, bit, false);
        i2c_set(bus, bit, true);
        i2c_set(bus, bit, false);
    }
    // Release SDA for ACK bit (slave pulls SDA low).
    i2c_set(bus, true, false);
    i2c_set(bus, true, true);
    const bool ack = !bus.get_sda(bus.ctx);
    i2c_set(bus, true, false);
    return ack;
}

inline uint8_t i2c_read_byte(const I2cBitBangBus& bus, bool ack) {
    uint8_t byte = 0u;
    i2c_set(bus, true, false);
    for (int i = 7; i >= 0; --i) {
        i2c_set(bus, true, true);
        if (bus.get_sda(bus.ctx)) byte |= static_cast<uint8_t>(1u << i);
        i2c_set(bus, true, false);
    }
    // Drive ACK (SDA low) or NACK (SDA high).
    i2c_set(bus, !ack, false);
    i2c_set(bus, !ack, true);
    i2c_set(bus, !ack, false);
    i2c_set(bus, true, false);
    return byte;
}

// Read `len` bytes starting at 8-bit register offset `reg` from 7-bit I2C device `addr7`.
inline bool i2c_read_reg_block(const I2cBitBangBus& bus, uint8_t addr7, uint8_t reg,
                               uint8_t* out, size_t len) {
    if (!bus.set_lines || !bus.get_sda || !out || len == 0u) return false;
    const uint8_t waddr = static_cast<uint8_t>((addr7 << 1) | 0u);
    const uint8_t raddr = static_cast<uint8_t>((addr7 << 1) | 1u);

    i2c_start(bus);
    if (!i2c_write_byte(bus, waddr) || !i2c_write_byte(bus, reg)) {
        i2c_stop(bus);
        return false;
    }
    // Repeated START for read phase.
    i2c_start(bus);
    if (!i2c_write_byte(bus, raddr)) {
        i2c_stop(bus);
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        out[i] = i2c_read_byte(bus, (i + 1u) < len);
    }
    i2c_stop(bus);
    return true;
}

// Write a single 8-bit register value `val` to 7-bit I2C device `addr7`.
inline bool i2c_write_reg(const I2cBitBangBus& bus, uint8_t addr7, uint8_t reg, uint8_t val) {
    if (!bus.set_lines || !bus.get_sda) return false;
    const uint8_t waddr = static_cast<uint8_t>((addr7 << 1) | 0u);
    i2c_start(bus);
    const bool ok = i2c_write_byte(bus, waddr) &&
                    i2c_write_byte(bus, reg) &&
                    i2c_write_byte(bus, val);
    i2c_stop(bus);
    return ok;
}

} // namespace fb
