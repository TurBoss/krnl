// vrtl: VirtIO devices whose threads carry out several requests at once, of any queue
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "virtio_workers.h"

namespace vrtl {

void VirtioWorkers::start() {
    for (uint32_t i = 0; i < _thread_count; ++i) _threads[i].start<VirtioWorkers, &VirtioWorkers::work>(*this);
}

// running() is false: no thread takes another request.
void VirtioWorkers::reset() {
    for (uint32_t i = 0; i < queues(); ++i) Guard(queue(i).mutex);
    for (uint32_t busy; (busy = __atomic_load_n(&_busy, __ATOMIC_SEQ_CST)) != 0;) futex_wait(_busy, busy);
}

void VirtioWorkers::work() {
    Chain chain;
    for (;;) {
        const uint32_t seen = _work.count();
        bool any = false;
        for (uint32_t i = 0; i < queues(); ++i)
            for (; take(i, chain); any = true) finish(i, chain, request(i, chain));
        if (any) continue;
        __atomic_add_fetch(&_idle, 1u, __ATOMIC_SEQ_CST);
        bool waits = false;
        for (uint32_t i = 0; i < queues() && running(); ++i) {
            Guard guard(queue(i).mutex);
            waits |= queue(i).ask(_vm, true);
        }
        if (!waits) _work.wait(seen);
        __atomic_sub_fetch(&_idle, 1u, __ATOMIC_SEQ_CST);
    }
}

bool VirtioWorkers::take(uint32_t i, Chain& chain) {
    Virtqueue& q = queue(i);
    Guard guard(q.mutex);
    if (!running() || !q.pop(_vm, chain)) return false;
    __atomic_add_fetch(&_busy, 1u, __ATOMIC_SEQ_CST);
    // Others take the next requests meanwhile; without any the guest need not tell of them.
    if (q.ask(_vm, __atomic_load_n(&_idle, __ATOMIC_SEQ_CST) != 0)) _work.signal(1);
    return true;
}

void VirtioWorkers::finish(uint32_t i, const Chain& chain, size_t written) {
    {
        Guard guard(queue(i).mutex);
        queue(i).push(_vm, chain, written);
        interrupt(i);
    }
    if (__atomic_sub_fetch(&_busy, 1u, __ATOMIC_SEQ_CST) == 0 && !running()) futex_wake(_busy);
}

} // namespace vrtl
