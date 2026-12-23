// vrtl: the PCI bus and its devices
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "pci.h"

#include "abi/pci.h"
#include "hw/pci_config.h"

namespace vrtl {

using namespace hw;

constexpr uint32_t kFirstPort = 0xC000, kPortsPerDevice = 0x100, kLastSlot = 31;
constexpr uint32_t kCommandIo = 1u, kCommandMaster = 4u, kCommandNoIntx = 1u << 10, kCommandBits = kCommandIo | kCommandMaster | kCommandNoIntx;
constexpr uint32_t kStatusIntx = 1u << 3, kBarIo = 1u, kPinA = 1u;
constexpr uint8_t kIrqs[] = {11, 10, 9, 5};
constexpr uint32_t kHostBridge = 0x12378086, kHostBridgeClass = 0x06000002; // as the 440FX

PciDevice::PciDevice(const PciId& id, uint32_t bar_size) : id_(id), bar_size_(bar_size), bar_(bar_size ? kBarIo : 0) {}

void PciDevice::assign(uint16_t port, uint8_t irq) {
    if (bar_size_) bar_ = port | kBarIo;
    command_ = kCommandIo | kCommandMaster;
    irq_line_ = guest_line_ = irq;
}

bool PciDevice::decodes(uint16_t port) const { return bar_size_ && (command_ & kCommandIo) && bar_at(port) < bar_size_; }

uint32_t PciDevice::config_read(uint32_t reg) const {
    switch (reg) {
    case abi::kPciRegVendorId: return id_.vendor | static_cast<uint32_t>(id_.device) << 16;
    case abi::kPciRegCommand: return command_ | (irq() ? kStatusIntx << 16 : 0u);
    case abi::kPciRegClassRev: return static_cast<uint32_t>(id_.cls) << 24 | static_cast<uint32_t>(id_.sub) << 16;
    case abi::kPciRegBar0: return bar_;
    case abi::kPciRegSubsys: return id_.vendor | static_cast<uint32_t>(id_.subsystem) << 16;
    case abi::kPciRegIrq: return guest_line_ | kPinA << 8;
    default: return 0;
    }
}

void PciDevice::config_write(uint32_t reg, uint32_t v, uint32_t mask) {
    v = (config_read(reg) & ~mask) | (v & mask);
    if (reg == abi::kPciRegCommand) command_ = static_cast<uint16_t>(v & kCommandBits);
    else if (reg == abi::kPciRegBar0 && bar_size_) bar_ = (v & 0xFFFFu & ~(bar_size_ - 1u)) | kBarIo;
    else if (reg == abi::kPciRegIrq) guest_line_ = static_cast<uint8_t>(v);
}

bool PciBus::add(PciDevice& device) {
    const uint32_t n = static_cast<uint32_t>(devices_.size());
    if (n >= kLastSlot || !devices_.push(&device)) return false;
    const uint8_t irq = kIrqs[n % sizeof(kIrqs)];
    device.assign(static_cast<uint16_t>(kFirstPort + n * kPortsPerDevice), irq);
    level_irqs_ |= static_cast<uint16_t>(1u << irq);
    return true;
}

void PciBus::config(uint32_t at, bool in, uint32_t size, uint32_t& v) {
    const uint32_t reg = address_ & 0xFCu, slot = address_ >> 11 & 31u, shift = at * 8u;
    if (!(address_ & kPciConfigEnable) || (address_ & 0x00FF0700u) != 0 || slot > devices_.size()) return; // bus 0, function 0
    if (slot == 0) {
        const uint32_t r = reg == abi::kPciRegVendorId ? kHostBridge : reg == abi::kPciRegClassRev ? kHostBridgeClass : 0;
        if (in) v = r >> shift;
        return;
    }
    PciDevice& device = *devices_[slot - 1u];
    if (in) v = device.config_read(reg) >> shift;
    else device.config_write(reg, v << shift, (size == 4 ? ~0u : (1u << size * 8u) - 1u) << shift);
}

bool PciBus::io(uint16_t port, bool in, uint32_t size, uint32_t& v) {
    if (port == kPciConfigAddr && size == 4) {
        if (in) v = address_;
        else address_ = v;
        return true;
    }
    if (port >= kPciConfigData && port <= kPciConfigEnd) {
        config(port - kPciConfigData, in, size, v);
        return true;
    }
    for (PciDevice* d : devices_) {
        if (!d->decodes(port)) continue;
        d->bar_io(d->bar_at(port), in, size, v);
        return true;
    }
    return false;
}

} // namespace vrtl
