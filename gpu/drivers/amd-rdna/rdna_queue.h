// AMD RDNA compute queue
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::rdna {

struct Device;

// One permanent VRAM allocation for the packet ring, queue state and writebacks.
// Submission waits for RELEASE_MEM so at most one dispatch is in flight.
struct Queue {
    uint32_t offset = 0;
    uint64_t wptr = 0;
    bool ready = false;
    uint32_t base = 0, rptr = 0, hw_wptr = 0, error = 0, active = 0, eop_rptr = 0, eop_wptr = 0, bell = 0;
};

struct QueueDispatch {
    uint64_t shader = 0; // 256-byte aligned MC address
    uint32_t groups[3] = {}, local[3] = {};
    uint32_t user[16] = {}, user_count = 0;
    uint32_t vgprs = 0, lds_bytes = 0;
};

// Requires loaded MEC firmware and VMID 0 access to VRAM. A failed submission
// that clears ready may have executed. Keep its allocations until device reset.
bool queue_init(Device& d, Queue& q);
void queue_stop(Device& d, Queue& q);
bool queue_dispatch(Device& d, Queue& q, const QueueDispatch& dispatch);

} // namespace fb::rdna
