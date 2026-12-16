// Embedded controller: register space and queries over its two ports
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "acpi/core/ec.h"

namespace acpi {

namespace {

constexpr uint8_t kOutputFull = 1, kInputFull = 2, kEvent = 0x20;
constexpr uint8_t kRead = 0x80, kWrite = 0x81, kQuery = 0x84;
constexpr uint32_t kStepUs = 50, kTimeoutUs = 500'000;

} // namespace

bool Ec::wait(const Machine& m, uint8_t mask, uint8_t want) const {
    for (uint32_t t = 0; t < kTimeoutUs; t += kStepUs) {
        uint64_t s = 0;
        if (!m.access(m.ctx, static_cast<Space>(command.space), command.addr, 1, false, &s)) return false;
        if ((s & mask) == want) return true;
        m.sleep_us(m.ctx, kStepUs);
    }
    return false;
}

bool Ec::send(const Machine& m, const Block& to, uint8_t v) const {
    uint64_t x = v;
    return wait(m, kInputFull, 0) && m.access(m.ctx, static_cast<Space>(to.space), to.addr, 1, true, &x);
}

bool Ec::receive(const Machine& m, uint8_t* v) const {
    uint64_t x = 0;
    if (!wait(m, kOutputFull, kOutputFull) || !m.access(m.ctx, static_cast<Space>(data.space), data.addr, 1, false, &x)) return false;
    *v = static_cast<uint8_t>(x);
    return true;
}

bool Ec::access(const Machine& m, uint64_t addr, bool write, uint8_t* v) const {
    if (!present() || addr > 0xFF) return false;
    if (locked && m.global_lock) m.global_lock(m.ctx, true);
    const bool ok = send(m, command, write ? kWrite : kRead) && send(m, data, static_cast<uint8_t>(addr)) &&
                    (write ? send(m, data, *v) && wait(m, kInputFull, 0) : receive(m, v));
    if (locked && m.global_lock) m.global_lock(m.ctx, false);
    return ok;
}

bool Ec::pending(const Machine& m) const {
    uint64_t s = 0;
    return present() && m.access(m.ctx, static_cast<Space>(command.space), command.addr, 1, false, &s) && s != 0xFF && (s & kEvent);
}

uint8_t Ec::query(const Machine& m) const {
    uint8_t n = 0;
    if (locked && m.global_lock) m.global_lock(m.ctx, true);
    const bool ok = send(m, command, kQuery) && receive(m, &n);
    if (locked && m.global_lock) m.global_lock(m.ctx, false);
    return ok ? n : 0;
}

} // namespace acpi
