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

PciDevice::PciDevice(const PciId& id, uint32_t bar_size) : _id(id), _bar_size(bar_size), _bar(bar_size ? kBarIo : 0) {}

void PciDevice::assign(uint16_t port, uint8_t irq) {
    if (_bar_size) _bar = port | kBarIo;
    _command = kCommandIo | kCommandMaster;
    _irq_line = _guest_line = irq;
}

bool PciDevice::decodes(uint16_t port) const { return _bar_size && (_command & kCommandIo) && bar_at(port) < _bar_size; }

uint32_t PciDevice::config_read(uint32_t reg) const {
    switch (reg) {
    case abi::kPciRegVendorId: return _id.vendor | static_cast<uint32_t>(_id.device) << 16;
    case abi::kPciRegCommand: return _command | (irq() ? kStatusIntx << 16 : 0u);
    case abi::kPciRegClassRev: return static_cast<uint32_t>(_id.cls) << 24 | static_cast<uint32_t>(_id.sub) << 16;
    case abi::kPciRegBar0: return _bar;
    case abi::kPciRegSubsys: return _id.vendor | static_cast<uint32_t>(_id.subsystem) << 16;
    case abi::kPciRegIrq: return _guest_line | kPinA << 8;
    default: return 0;
    }
}

void PciDevice::config_write(uint32_t reg, uint32_t v, uint32_t mask) {
    v = (config_read(reg) & ~mask) | (v & mask);
    if (reg == abi::kPciRegCommand) _command = static_cast<uint16_t>(v & kCommandBits);
    else if (reg == abi::kPciRegBar0 && _bar_size) _bar = (v & 0xFFFFu & ~(_bar_size - 1u)) | kBarIo;
    else if (reg == abi::kPciRegIrq) _guest_line = static_cast<uint8_t>(v);
}

bool PciBus::add(PciDevice& device) {
    const uint32_t n = static_cast<uint32_t>(_devices.size());
    if (n >= kLastSlot || !_devices.push(&device)) return false;
    const uint8_t irq = kIrqs[n % sizeof(kIrqs)];
    device.assign(static_cast<uint16_t>(kFirstPort + n * kPortsPerDevice), irq);
    _level_irqs |= static_cast<uint16_t>(1u << irq);
    return true;
}

void PciBus::config(uint32_t at, bool in, uint32_t size, uint32_t& v) {
    const uint32_t reg = _address & 0xFCu, slot = _address >> 11 & 31u, shift = at * 8u;
    if (!(_address & kPciConfigEnable) || (_address & 0x00FF0700u) != 0 || slot > _devices.size()) return; // bus 0, function 0
    if (slot == 0) {
        const uint32_t r = reg == abi::kPciRegVendorId ? kHostBridge : reg == abi::kPciRegClassRev ? kHostBridgeClass : 0;
        if (in) v = r >> shift;
        return;
    }
    PciDevice& device = *_devices[slot - 1u];
    if (in) v = device.config_read(reg) >> shift;
    else device.config_write(reg, v << shift, (size == 4 ? ~0u : (1u << size * 8u) - 1u) << shift);
}

bool PciBus::io(uint16_t port, bool in, uint32_t size, uint32_t& v) {
    if (port == kPciConfigAddr && size == 4) {
        if (in) v = _address;
        else _address = v;
        return true;
    }
    if (port >= kPciConfigData && port <= kPciConfigEnd) {
        config(port - kPciConfigData, in, size, v);
        return true;
    }
    for (PciDevice* d : _devices) {
        if (!d->decodes(port)) continue;
        d->bar_io(d->bar_at(port), in, size, v);
        return true;
    }
    return false;
}

} // namespace vrtl
