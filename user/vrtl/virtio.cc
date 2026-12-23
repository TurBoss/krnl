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
    pfn_ = pfn;
    next_ = used_ = 0;
}

bool Virtqueue::pop(Vm& vm, Chain& chain) {
    if (!ready() || !vm.at(avail(), used() - avail())) return false;
    if (vm.get<uint16_t>(avail() + kVringIdx) == next_) return false;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    chain.head_ = vm.get<uint16_t>(avail() + kVringEntries + next_ % kSize * 2u);
    chain.spans_.clear();
    chain.readable_ = chain.writable_ = chain.first_writable_ = 0;
    ++next_;
    uint16_t at = chain.head_;
    for (uint32_t n = 0; n < kSize; ++n) { // a longer one is a loop
        if (at >= kSize) break;
        const VirtqDesc d = vm.get<VirtqDesc>(static_cast<uint64_t>(pfn_) * kVringPage + at * sizeof(VirtqDesc));
        uint8_t* data = vm.at(d.addr, d.len);
        const bool writable = d.flags & kVringDescFWrite;
        if (!data || (!writable && chain.writable_) || !chain.spans_.push({data, d.len})) break;
        (writable ? chain.writable_ : chain.readable_) += d.len;
        if (!writable) chain.first_writable_ = chain.spans_.size();
        if (!(d.flags & kVringDescFNext)) return true;
        at = d.next;
    }
    set_pfn(0);
    return false;
}

void Virtqueue::push(Vm& vm, const Chain& chain, uint32_t written) {
    vm.put(used() + kVringEntries + used_ % kSize * sizeof(VirtqUsedElem), VirtqUsedElem{chain.head_, written});
    __atomic_thread_fence(__ATOMIC_RELEASE);
    vm.put(used() + kVringIdx, ++used_);
}

bool Virtqueue::wants_irq(Vm& vm) const { return ready() && !(vm.get<uint16_t>(avail()) & kVringAvailNoInterrupt); }

VirtioDevice::VirtioDevice(Vm& vm, const PciId& id, uint32_t features, uint32_t queues) : PciDevice(id, kBarSize), vm_(vm), offered_(features) { queues_.resize(queues); }

void VirtioDevice::complete(uint32_t queue, const Chain& chain, size_t written) { queues_[queue].push(vm_, chain, static_cast<uint32_t>(written)); }

void VirtioDevice::interrupt(uint32_t queue) {
    if (queues_[queue].wants_irq(vm_)) isr_ |= kVirtioIsrQueue;
}

void VirtioDevice::bar_io(uint32_t at, bool in, uint32_t size, uint32_t& v) {
    Virtqueue* q = selected_ < queues_.size() ? &queues_[selected_] : nullptr;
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
        case kVirtioLegacyDevFeatures: v = offered_; break;
        case kVirtioLegacyDrvFeatures: v = accepted_; break;
        case kVirtioLegacyQueuePfn: v = q ? q->pfn() : 0; break;
        case kVirtioLegacyQueueSize: v = q ? Virtqueue::kSize : 0; break;
        case kVirtioLegacyQueueSel: v = selected_; break;
        case kVirtioLegacyStatus: v = status_; break;
        case kVirtioLegacyIsr:
            v = isr_;
            isr_ = 0;
            break;
        default: v = 0; break;
        }
        return;
    }
    switch (at) {
    case kVirtioLegacyDrvFeatures: accepted_ = v & offered_; break;
    case kVirtioLegacyQueuePfn:
        if (q) q->set_pfn(v);
        break;
    case kVirtioLegacyQueueSel: selected_ = static_cast<uint16_t>(v); break;
    case kVirtioLegacyNotify:
        if ((v & 0xFFFFu) < queues_.size()) notify(v & 0xFFFFu);
        break;
    case kVirtioLegacyStatus:
        status_ = static_cast<uint8_t>(v);
        if (status_ != 0) break;
        for (Virtqueue& each : queues_) each.set_pfn(0);
        accepted_ = isr_ = 0;
        selected_ = 0;
        reset();
        break;
    default: break;
    }
}

} // namespace vrtl
