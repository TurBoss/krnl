// Generic bit-banged I2C master (GPIO/DDC lines) with clock stretching and bus recovery
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/i2c.h"

namespace i2c {

// Line callbacks: true releases (open-drain high), false drives low.
struct BitBangOps {
    void (*set_lines)(void* ctx, bool sda_hi, bool scl_hi);
    bool (*get_sda)(void* ctx);
    bool (*get_scl)(void* ctx);   // optional: enables clock stretching and stuck-SCL detection
};

struct BitBang {
    Adapter  ad;
    const BitBangOps* ops = nullptr;
    void*    ctx = nullptr;
    uint32_t half_us = 5;          // half SCL period: 5 us = 100 kHz standard mode
    uint32_t stretch_us = 100000;  // clock-stretching limit before the transfer fails
    bool     multi_master = false; // check SDA while sending ones (arbitration)
    bool     sda = true;
    bool     scl = true;
};

// Wires bb.ad to the bit-bang algorithm; name is copied into the adapter name.
void bit_init(BitBang& bb, const BitBangOps* ops, void* ctx, const char* name);

// Up to nine SCL pulses until a stuck slave releases SDA, then STOP (I2C spec 3.1.16).
int32_t bit_recover(BitBang& bb);

} // namespace i2c
