// The machine as the AML interpreter sees it: memory, ports, PCI configuration, embedded controller
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "acpi/core/ec.h"
#include "user/common/ring_client.h"

namespace acpi {

class Hardware {
public:
    explicit Hardware(abi::IoRing& ring) : ring_(ring) {}

    bool init(void (*notify)(const Node* n, uint64_t value));
    const Machine& machine() const { return m_; }
    const uint8_t* map(uint64_t addr, uint64_t bytes); // stays mapped
    void set_fadt(const Fadt& f);
    bool port_access() const { return ports_; }

    Ec ec;

private:
    struct Window {
        uint64_t base, len;
        uint8_t* va;
    };

    static bool access(void* ctx, Space space, uint64_t addr, uint32_t bytes, bool write, uint64_t* v);
    bool memory(uint64_t addr, uint32_t bytes, bool write, uint64_t* v);
    bool port(uint64_t addr, uint32_t bytes, bool write, uint64_t* v);
    bool pci(uint64_t addr, uint32_t bytes, bool write, uint64_t* v);
    void sleep_us(uint64_t us);
    uint64_t uptime_ms();
    void global_lock(bool take);

    abi::IoRing& ring_;
    Machine m_{};
    usr::Vec<Window> windows_;
    Fadt fadt_{};
    uint32_t* lock_word_ = nullptr;
    uint32_t lock_depth_ = 0;
    int32_t time_fd_ = -1;
    bool ports_ = false;
};

} // namespace acpi
