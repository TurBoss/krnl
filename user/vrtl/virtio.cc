// vrtl: legacy VirtIO PCI devices
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "virtio.h"

#include "libc/string.h"

namespace vrtl {

using namespace hw;

size_t Chain::read(size_t at, void* to, size_t n) const {
    uint8_t* p = static_cast<uint8_t*>(to);
    each(false, at, n, [&](const uint8_t* data, size_t part) { return memcpy(p, data, part), p += part, true; });
    return static_cast<size_t>(p - static_cast<uint8_t*>(to));
}

size_t Chain::write(size_t at, const void* from, size_t n) {
    const uint8_t* p = static_cast<const uint8_t*>(from);
    each(true, at, n, [&](uint8_t* data, size_t part) { return memcpy(data, p, part), p += part, true; });
    return static_cast<size_t>(p - static_cast<const uint8_t*>(from));
}

void Virtqueue::set_pfn(uint32_t pfn) {
    _pfn = pfn;
    _next = _used = 0;
}

bool Virtqueue::pop(Vm& vm, Chain& chain) {
    if (!ready() || !vm.at(avail(), used() - avail())) return false;
    if (vm.get<uint16_t>(avail() + kVringIdx) == _next) return false;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    chain._head = vm.get<uint16_t>(avail() + kVringEntries + _next % kSize * 2u);
    chain._spans.clear();
    chain._readable = chain._writable = chain._first_writable = 0;
    ++_next;
    uint16_t at = chain._head;
    for (uint32_t n = 0; n < kSize; ++n) { // a longer one is a loop
        if (at >= kSize) break;
        const VirtqDesc d = vm.get<VirtqDesc>(static_cast<uint64_t>(_pfn) * kVringPage + at * sizeof(VirtqDesc));
        uint8_t* data = vm.at(d.addr, d.len);
        const bool writable = d.flags & kVringDescFWrite;
        if (!data || (!writable && chain._writable) || !chain._spans.push({data, d.len})) break;
        (writable ? chain._writable : chain._readable) += d.len;
        if (!writable) chain._first_writable = chain._spans.size();
        if (!(d.flags & kVringDescFNext)) return true;
        at = d.next;
    }
    set_pfn(0);
    return false;
}

void Virtqueue::push(Vm& vm, const Chain& chain, uint32_t written) {
    vm.put(used() + kVringEntries + _used % kSize * sizeof(VirtqUsedElem), VirtqUsedElem{chain._head, written});
    __atomic_thread_fence(__ATOMIC_RELEASE);
    vm.put(used() + kVringIdx, ++_used);
}

bool Virtqueue::wants_irq(Vm& vm) const { return ready() && !(vm.get<uint16_t>(avail()) & kVringAvailNoInterrupt); }

VirtioDevice::VirtioDevice(Vm& vm, const PciId& id, uint32_t features, uint32_t queues) : PciDevice(id, kBarSize), _vm(vm), _offered(features) { _queues.resize(queues); }

void VirtioDevice::complete(uint32_t queue, const Chain& chain, size_t written) { _queues[queue].push(_vm, chain, static_cast<uint32_t>(written)); }

void VirtioDevice::interrupt(uint32_t queue) {
    if (_queues[queue].wants_irq(_vm)) _isr |= kVirtioIsrQueue;
}

void VirtioDevice::bar_io(uint32_t at, bool in, uint32_t size, uint32_t& v) {
    Virtqueue* q = _selected < _queues.size() ? &_queues[_selected] : nullptr;
    if (at >= kVirtioLegacyConfig) {
        if (!in) return;
        size_t n = 0;
        const uint8_t* c = config(n);
        v = 0;
        for (uint32_t i = 0, from = at - kVirtioLegacyConfig; i < size && from + i < n; ++i) v |= static_cast<uint32_t>(c[from + i]) << i * 8u;
        return;
    }
    if (in) {
        switch (at) {
        case kVirtioLegacyDevFeatures: v = _offered; break;
        case kVirtioLegacyDrvFeatures: v = _accepted; break;
        case kVirtioLegacyQueuePfn: v = q ? q->pfn() : 0; break;
        case kVirtioLegacyQueueSize: v = q ? Virtqueue::kSize : 0; break;
        case kVirtioLegacyQueueSel: v = _selected; break;
        case kVirtioLegacyStatus: v = _status; break;
        case kVirtioLegacyIsr:
            v = _isr;
            _isr = 0;
            break;
        default: v = 0; break;
        }
        return;
    }
    switch (at) {
    case kVirtioLegacyDrvFeatures: _accepted = v & _offered; break;
    case kVirtioLegacyQueuePfn:
        if (q) q->set_pfn(v);
        break;
    case kVirtioLegacyQueueSel: _selected = static_cast<uint16_t>(v); break;
    case kVirtioLegacyNotify:
        if ((v & 0xFFFFu) < _queues.size()) notify(v & 0xFFFFu);
        break;
    case kVirtioLegacyStatus:
        _status = static_cast<uint8_t>(v);
        if (_status != 0) break;
        for (Virtqueue& each : _queues) each.set_pfn(0);
        _accepted = _isr = 0;
        _selected = 0;
        reset();
        break;
    default: break;
    }
}

} // namespace vrtl
