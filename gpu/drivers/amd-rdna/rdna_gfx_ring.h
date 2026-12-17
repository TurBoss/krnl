// GFX graphics command processor, one synchronous VMID 0 queue.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stdint.h>

namespace fb::rdna {

struct Device;

struct GfxRing {
    uint64_t wptr = 0;
    uint32_t offset = 0, rptr = 0, status = 0;
    bool ready = false;
};

constexpr uint32_t kGfxMaxDwords = 8192;

bool gfx_ring_init(Device& dev, GfxRing& ring);
// Submit native-endian PM4 built by the driver only. Each submission starts
// with CLEAR_STATE. RELEASE_MEM makes all results visible before returning.
bool gfx_ring_submit(Device& dev, GfxRing& ring, const uint32_t* pm4, uint32_t count);
void gfx_ring_stop(Device& dev, GfxRing& ring);

} // namespace fb::rdna
