// State of a battery, from the ACPI methods _BIF, _BIX and _BST or the registers of a Smart Battery
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "acpi/client/value.h"

namespace battery {

inline constexpr uint32_t kUnknown = ~0u;

using Text = usr::Vec<char>;

struct Info { // changes rarely
    bool amps = false; // capacities in mAh and rates in mA, else in mWh and mW
    uint32_t design = kUnknown, full = kUnknown, design_mv = kUnknown, cycles = kUnknown;
    Text model, serial, type, maker;
};

struct Status {
    bool charging = false, discharging = false, critical = false;
    uint32_t rate = kUnknown, remain = kUnknown, mv = kUnknown;
    uint32_t tenth_k = kUnknown; // temperature
};

// The values that _BIX or _BIF and _BST returned.
bool parse_info(acpi::Reader r, bool extended, Info& out);
bool parse_status(acpi::Reader r, Status& out);

// Smart Battery Data Specification 1.1. Bus has read_word(addr, cmd, &v) and read_block(addr, cmd, out).
inline constexpr uint16_t kSmartBattery = 0x0B, kSmartManager = 0x0A;
inline constexpr uint8_t kManagerState = 0x01; // bits 0-3: battery present, 12-15: battery on the bus

struct SmartWords {
    uint16_t mode = 0, mv = 0, remain = 0, full = 0, status = 0, design = 0, design_mv = 0, spec = 0, tenth_k = 0, cycles = 0;
    uint16_t current = 0; // signed, negative when discharging
};
void from_smart(const SmartWords& w, Info& info, Status& status);

template <class Bus> bool read_smart(Bus& bus, Info& info, Status& status) {
    SmartWords w;
    struct { uint8_t cmd; uint16_t* to; } const words[] = {
        {0x03, &w.mode}, {0x08, &w.tenth_k}, {0x09, &w.mv}, {0x0A, &w.current}, {0x0F, &w.remain}, {0x10, &w.full},
        {0x16, &w.status}, {0x17, &w.cycles}, {0x18, &w.design}, {0x19, &w.design_mv}, {0x1A, &w.spec}};
    for (const auto& r : words) if (!bus.read_word(kSmartBattery, r.cmd, r.to)) return false;
    from_smart(w, info, status);
    struct { uint8_t cmd; Text* to; } const texts[] = {{0x20, &info.maker}, {0x21, &info.model}, {0x22, &info.type}};
    for (const auto& t : texts) {
        uint8_t b[32];
        const int32_t n = bus.read_block(kSmartBattery, t.cmd, b);
        t.to->clear();
        if (n > 0) t.to->append(reinterpret_cast<const char*>(b), static_cast<size_t>(n));
    }
    return true;
}

uint32_t percent(const Info& i, const Status& s);
uint32_t minutes(const Info& i, const Status& s); // until it is empty or full
const char* state(const Info& i, const Status& s);
// "battery0 state=.. percent=.." without the end of the line; unknown values are left out.
void format(Text& t, uint32_t index, const Info& i, const Status& s);

} // namespace battery
