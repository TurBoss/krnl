// vrtl: the PCI bus and its devices
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"
#include "libc/poll.h"

#include <stddef.h>
#include <stdint.h>

namespace vrtl {

struct PciId {
    uint16_t vendor, device, subsystem;
    uint8_t cls, sub;
};

// A device with at most one BAR, of I/O ports
class PciDevice {
public:
    PciDevice(const PciId& id, uint32_t bar_size);
    virtual ~PciDevice() = default;

    // An access of size bytes at an offset into the BAR
    virtual void bar_io(uint32_t at, bool in, uint32_t size, uint32_t& v) = 0;
    virtual bool irq() const = 0;

    // Descriptors of the host it waits for. service() steps over them after a poll() and
    // tells if there was something to do.
    virtual void add_fds(usr::Vec<pollfd>&) {}
    virtual bool service(const pollfd*&, uint64_t /*now*/) { return false; }
    virtual uint64_t deadline() const { return ~0ull; } // when it wants service() anyway

    // What the firmware of a PC would do
    void assign(uint16_t port, uint8_t irq);
    uint8_t irq_line() const { return irq_line_; }

    uint32_t config_read(uint32_t reg) const;
    void config_write(uint32_t reg, uint32_t v, uint32_t mask);
    bool decodes(uint16_t port) const;
    uint32_t bar_at(uint16_t port) const { return port - (bar_ & ~3u); }

private:
    PciId id_;
    uint32_t bar_size_, bar_;
    uint16_t command_ = 0;
    uint8_t irq_line_ = 0, guest_line_ = 0; // the wire, and the register that tells of it
};

class PciBus {
public:
    // The bus does not own its devices. Each gets a slot, ports and an interrupt; false if none are left.
    bool add(PciDevice& device);
    size_t size() const { return devices_.size(); }
    PciDevice& operator[](size_t i) const { return *devices_[i]; }

    // The configuration ports and those of the devices; false if the port is neither
    bool io(uint16_t port, bool in, uint32_t size, uint32_t& v);
    uint16_t level_irqs() const { return level_irqs_; }

private:
    void config(uint32_t at, bool in, uint32_t size, uint32_t& v);

    usr::Vec<PciDevice*> devices_; // slot 1 and up
    uint32_t address_ = 0;
    uint16_t level_irqs_ = 0;
};

} // namespace vrtl
