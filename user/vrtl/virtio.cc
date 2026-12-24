// vrtl: VirtIO 1.x PCI devices, with the registers of legacy ones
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

void Virtqueue::reset() {
    desc = avail = used = 0;
    size = kMax, vector = kVirtioNoVector;
    enabled = event_idx = false;
    _next = _used = _told = 0;
}

bool Virtqueue::pop(Vm& vm, Chain& chain) {
    if (!enabled || vm.get<uint16_t>(avail + kVringIdx) == _next) return false;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    uint16_t at = vm.get<uint16_t>(avail + kVringEntries + _next % size * 2u);
    chain._head = at;
    chain._spans.clear();
    chain._readable = chain._writable = chain._first_writable = 0;
    ++_next;
    uint64_t table = desc;
    uint32_t entries = size;
    bool indirect = false;
    for (uint32_t n = 0; n < entries && at < entries; ++n) { // a longer one is a loop
        const VirtqDesc d = vm.get<VirtqDesc>(table + at * sizeof(VirtqDesc));
        if (d.flags & kVringDescFIndirect) {
            if (indirect || (d.flags & (kVringDescFNext | kVringDescFWrite)) || d.len == 0 || d.len % sizeof(VirtqDesc) || d.len / sizeof(VirtqDesc) > 0x8000u || !vm.at(d.addr, d.len)) break;
            indirect = true;
            table = d.addr, entries = d.len / sizeof(VirtqDesc);
            at = 0, n = ~0u;
            continue;
        }
        uint8_t* data = vm.at(d.addr, d.len);
        const bool writable = d.flags & kVringDescFWrite;
        if (!data || (!writable && chain._writable) || !chain._spans.push({data, d.len})) break;
        (writable ? chain._writable : chain._readable) += d.len;
        if (!writable) chain._first_writable = chain._spans.size();
        if (!(d.flags & kVringDescFNext)) return true;
        at = d.next;
    }
    enabled = false;
    return false;
}

void Virtqueue::put(Vm& vm, uint16_t head, size_t written) {
    vm.put(used + kVringEntries + _used++ % size * sizeof(VirtqUsedElem), VirtqUsedElem{head, static_cast<uint32_t>(written)});
}

void Virtqueue::publish(Vm& vm) {
    __atomic_thread_fence(__ATOMIC_RELEASE);
    vm.put(used + kVringIdx, _used);
}

bool Virtqueue::ask(Vm& vm, bool wanted) {
    if (!enabled) return false;
    if (event_idx) {
        if (wanted) vm.put(avail_event(), _next);
    } else {
        vm.put(used, wanted ? uint16_t{0} : kVringUsedNoNotify);
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return waiting(vm) != 0;
}

bool Virtqueue::wants_irq(Vm& vm) {
    const uint16_t old = _told;
    if (!enabled || old == _used) return false;
    _told = _used;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (!event_idx) return !(vm.get<uint16_t>(avail) & kVringAvailNoInterrupt);
    return vring_need_event(vm.get<uint16_t>(used_event()), _used, old);
}

VirtioDevice::VirtioDevice(Vm& vm, const PciId& id, uint64_t features, uint32_t queues)
    : PciDevice(id, kPorts, kMemory, queues + 1u), _vm(vm), _offered(features | kVirtioFVersion1 | kVirtioFIndirect | kVirtioFEventIdx), _queues(new Virtqueue[queues]), _queue_count(queues) {
    auto capability = [this](VirtioPciCapType type, uint8_t bar, uint32_t offset, uint32_t length) {
        struct [[gnu::packed]] {
            VirtioPciCap cap;
            uint32_t notify_multiplier; // 0: all queues share the port
        } c{{kPciCapVendor, 0, static_cast<uint8_t>(type == kVirtioCapNotify ? sizeof(c) : sizeof(c.cap)), type, bar, 0, 0, offset, length}, 0};
        add_capability(&c, c.cap.bytes);
    };
    capability(kVirtioCapCommon, 1, 0, kVirtioCommonBytes);
    capability(kVirtioCapIsr, 1, kIsr, 1);
    capability(kVirtioCapDevice, 1, kDevice, 0x1000);
    capability(kVirtioCapNotify, 0, kVirtioLegacyNotify, 2); // the first one is preferred, and a port needs no decoding
    capability(kVirtioCapNotify, 1, kNotify, 2);
}

VirtioDevice::~VirtioDevice() { delete[] _queues; }

uint8_t VirtioDevice::take_isr() {
    Guard guard(_isr_mutex);
    const uint8_t v = _isr;
    _isr = 0;
    set_line(false);
    return v;
}

void VirtioDevice::raise_isr(uint8_t bit) {
    Guard guard(_isr_mutex);
    _isr |= bit;
    set_line(true);
}

void VirtioDevice::interrupt(uint32_t i) {
    Virtqueue& q = _queues[i];
    if (!q.wants_irq(_vm)) return;
    if (msix_enabled()) message(q.vector);
    else raise_isr(kVirtioIsrQueue);
}

void VirtioDevice::config_changed() {
    if (!running()) return;
    if (msix_enabled()) message(_config_vector);
    else raise_isr(kVirtioIsrConfig);
}

void VirtioDevice::set_status(uint8_t v) {
    if (v == 0) {
        __atomic_store_n(&_status, uint8_t{0}, __ATOMIC_SEQ_CST);
        reset();
        for (uint32_t i = 0; i < _queue_count; ++i) {
            Guard guard(_queues[i].mutex);
            _queues[i].reset();
        }
        _accepted = 0;
        _selected = 0, _config_vector = kVirtioNoVector;
        take_isr();
        return;
    }
    if ((v & kVirtioStatusFeaturesOk) && !(_status & kVirtioStatusFeaturesOk) && ((_accepted & ~_offered) || !accepted(kVirtioFVersion1))) v &= static_cast<uint8_t>(~kVirtioStatusFeaturesOk);
    const bool starts = (v & kVirtioStatusDriverOk) && !(_status & kVirtioStatusDriverOk);
    for (uint32_t i = 0; starts && i < _queue_count; ++i) {
        Guard guard(_queues[i].mutex);
        _queues[i].event_idx = accepted(kVirtioFEventIdx);
    }
    __atomic_store_n(&_status, v, __ATOMIC_SEQ_CST);
    if (starts) activate();
}

// The rings follow each other, the used one on the next page.
void VirtioDevice::set_legacy_queue(Virtqueue& q, uint32_t page) {
    Guard guard(q.mutex);
    if (q.enabled && page != 0) return;
    q.desc = static_cast<uint64_t>(page) * kVringPage;
    q.avail = q.desc + q.size * sizeof(VirtqDesc);
    q.used = (q.avail + kVringEntries + (q.size + 1u) * 2u + kVringPage - 1u) & ~uint64_t{kVringPage - 1u};
    q.enabled = page != 0;
}

void VirtioDevice::config_io(uint32_t at, bool in, uint32_t size, uint32_t& v) {
    if (!in) return config_write(at, size, v);
    size_t n = 0;
    const uint8_t* c = config(n);
    v = 0;
    for (uint32_t i = 0; i < size && at + i < n; ++i) v |= static_cast<uint32_t>(c[at + i]) << i * 8u;
}

void VirtioDevice::kick(uint32_t v) {
    if ((v & 0xFFFFu) < _queue_count && running()) notify(v & 0xFFFFu);
}

void VirtioDevice::port_io(uint32_t at, bool in, uint32_t size, uint32_t& v) {
    if (at == kVirtioLegacyNotify && !in) return kick(v);
    Guard guard(_mutex);
    const uint32_t first = msix_enabled() ? kVirtioLegacyMsixConfig : kVirtioLegacyConfig;
    if (at >= first) return config_io(at - first, in, size, v);
    Virtqueue* q = _selected < _queue_count ? &_queues[_selected] : nullptr;
    if (in) {
        switch (at) {
        case kVirtioLegacyDevFeatures: v = static_cast<uint32_t>(_offered); break;
        case kVirtioLegacyDrvFeatures: v = static_cast<uint32_t>(_accepted); break;
        case kVirtioLegacyQueuePfn: v = q ? static_cast<uint32_t>(q->desc / kVringPage) : 0; break;
        case kVirtioLegacyQueueSize: v = q ? q->size : 0; break;
        case kVirtioLegacyQueueSel: v = _selected; break;
        case kVirtioLegacyStatus: v = _status; break;
        case kVirtioLegacyIsr: v = take_isr(); break;
        case kVirtioLegacyConfigVector: v = _config_vector; break;
        case kVirtioLegacyQueueVector: v = q ? q->vector : kVirtioNoVector; break;
        default: v = 0; break;
        }
        return;
    }
    switch (at) {
    case kVirtioLegacyDrvFeatures: _accepted = v & _offered; break;
    case kVirtioLegacyQueuePfn:
        if (q) set_legacy_queue(*q, v);
        break;
    case kVirtioLegacyQueueSel: _selected = static_cast<uint16_t>(v); break;
    case kVirtioLegacyStatus: set_status(static_cast<uint8_t>(v)); break;
    case kVirtioLegacyConfigVector: _config_vector = set_vector(v & 0xFFFFu); break;
    case kVirtioLegacyQueueVector:
        if (q) {
            Guard qguard(q->mutex);
            q->vector = set_vector(v & 0xFFFFu);
        }
        break;
    default: break;
    }
}

uint32_t VirtioDevice::common_read(uint32_t at) const {
    const Virtqueue* q = _selected < _queue_count ? &_queues[_selected] : nullptr;
    switch (at) {
    case kVirtioCommonDevFeatureSel: return _offered_half;
    case kVirtioCommonDevFeature: return _offered_half < 2 ? static_cast<uint32_t>(_offered >> _offered_half * 32u) : 0;
    case kVirtioCommonDrvFeatureSel: return _accepted_half;
    case kVirtioCommonDrvFeature: return _accepted_half < 2 ? static_cast<uint32_t>(_accepted >> _accepted_half * 32u) : 0;
    case kVirtioCommonMsix: return _config_vector;
    case kVirtioCommonQueues: return _queue_count;
    case kVirtioCommonStatus: return _status;
    case kVirtioCommonQueueSel: return _selected;
    default: break;
    }
    if (!q) return 0;
    switch (at) {
    case kVirtioCommonQueueSize: return q->size;
    case kVirtioCommonQueueMsix: return q->vector;
    case kVirtioCommonQueueEnable: return q->enabled;
    case kVirtioCommonQueueDesc: return static_cast<uint32_t>(q->desc);
    case kVirtioCommonQueueDesc + 4u: return static_cast<uint32_t>(q->desc >> 32);
    case kVirtioCommonQueueAvail: return static_cast<uint32_t>(q->avail);
    case kVirtioCommonQueueAvail + 4u: return static_cast<uint32_t>(q->avail >> 32);
    case kVirtioCommonQueueUsed: return static_cast<uint32_t>(q->used);
    case kVirtioCommonQueueUsed + 4u: return static_cast<uint32_t>(q->used >> 32);
    default: return 0;
    }
}

void VirtioDevice::common(uint32_t at, bool in, uint32_t size, uint32_t& v) {
    if (in) {
        const uint32_t word = common_read(at);
        v = size == 4 ? word : word & ((1u << size * 8u) - 1u);
        return;
    }
    Virtqueue* q = _selected < _queue_count ? &_queues[_selected] : nullptr;
    auto half = [&](uint64_t& address) { address = at & 4u ? (address & 0xFFFFFFFFu) | static_cast<uint64_t>(v) << 32 : (address & ~0xFFFFFFFFull) | v; };
    switch (at) {
    case kVirtioCommonDevFeatureSel: _offered_half = v; return;
    case kVirtioCommonDrvFeatureSel: _accepted_half = v; return;
    case kVirtioCommonDrvFeature:
        if (_accepted_half < 2 && !(_status & kVirtioStatusFeaturesOk)) _accepted = _accepted_half ? (_accepted & 0xFFFFFFFFu) | static_cast<uint64_t>(v) << 32 : (_accepted & ~0xFFFFFFFFull) | v;
        return;
    case kVirtioCommonMsix: _config_vector = set_vector(v & 0xFFFFu); return;
    case kVirtioCommonStatus: set_status(static_cast<uint8_t>(v)); return;
    case kVirtioCommonQueueSel: _selected = static_cast<uint16_t>(v); return;
    default: break;
    }
    if (!q) return;
    Guard qguard(q->mutex);
    if (at == kVirtioCommonQueueMsix) q->vector = set_vector(v & 0xFFFFu);
    if (q->enabled) return;
    switch (at) {
    case kVirtioCommonQueueSize:
        if (v != 0 && v <= Virtqueue::kMax && !(v & (v - 1u))) q->size = static_cast<uint16_t>(v);
        break;
    case kVirtioCommonQueueEnable: q->enabled = v == 1u; break;
    case kVirtioCommonQueueDesc:
    case kVirtioCommonQueueDesc + 4u: half(q->desc); break;
    case kVirtioCommonQueueAvail:
    case kVirtioCommonQueueAvail + 4u: half(q->avail); break;
    case kVirtioCommonQueueUsed:
    case kVirtioCommonQueueUsed + 4u: half(q->used); break;
    default: break;
    }
}

void VirtioDevice::memory_io(uint32_t at, bool in, uint32_t size, uint32_t& v) {
    if (in) v = 0;
    if (at == kIsr && in) {
        v = take_isr();
        return;
    }
    if (at == kNotify && !in) return kick(v);
    Guard guard(_mutex);
    if (at >= kDevice) config_io(at - kDevice, in, size, v);
    else if (at < kVirtioCommonBytes) common(at, in, size, v);
}

} // namespace vrtl
