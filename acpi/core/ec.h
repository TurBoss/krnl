// Embedded controller: register space and queries over its two ports
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "acpi/core/fadt.h"

namespace acpi {

struct Ec {
    Node* node = nullptr;
    Block data{}, command{};
    uint32_t gpe = ~0u;
    bool locked = false; // _GLK: accesses take the global lock

    bool present() const { return command.addr != 0; }
    bool access(const Machine& m, uint64_t addr, bool write, uint8_t* v) const;
    bool pending(const Machine& m) const; // a query waits
    uint8_t query(const Machine& m) const; // its number, 0 for none

private:
    bool wait(const Machine& m, uint8_t mask, uint8_t want) const;
    bool send(const Machine& m, const Block& to, uint8_t v) const;
    bool receive(const Machine& m, uint8_t* v) const;
};

} // namespace acpi
