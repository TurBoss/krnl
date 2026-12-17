// SMBus host interface in the registers of an ACPI embedded controller
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "busses/smbus_host.h"

namespace i2c {

struct EcSmbus {
    SmbusHost host;
    uint8_t base = 0; // first register
    void* ctx = nullptr;
    bool (*read)(void* ctx, uint32_t reg, uint8_t* out, uint32_t n) = nullptr;
    // Pairs of register and value, which nobody else's accesses interrupt.
    bool (*write)(void* ctx, const uint8_t* pairs, uint32_t bytes) = nullptr;
    void (*sleep_ms)(void* ctx, uint32_t ms) = nullptr;
};

// Alarms that devices send to the host are counted like Host Notify messages.
void ec_smbus_init(EcSmbus& b, const char* name, bool pec);

} // namespace i2c
