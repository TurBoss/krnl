// RDNA device access and private VRAM. Register indices are in dwords.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "drivers/amd-rdna/rdna_cg.h"
#include "drivers/amd-rdna/rdna_queue.h"
#include "drivers/amd-rdna/rdna_gfx_ring.h"
#include "drivers/amd-rdna/rdna_graphics_cg.h"
#include "drivers/common/gpu_util.h"
#include "drivers/fb_drv.h"

namespace fb::rdna {

inline void raw_buffer(uint8_t* dst, uint64_t address, uint32_t bytes) {
    abi::wr_le64(dst, address);
    abi::wr_le32(dst + 8, bytes & ~3u);
    abi::wr_le32(dst + 12, kRawBufferControl);
}

struct Device {
    FbDev base;
    Queue queue;
    GfxRing gfx;
    GraphicsShaders solid, flat, texture;
    uint32_t probe_pixel = 0, probe_z = 0;
    uint32_t render = 0, render_bytes = 0;
    uint32_t draws = 0, sampled = 0, direct = 0, native_vs = 0, indexed = 0, clears = 0;
    uint32_t direct_vb = 0, direct_ib = 0;
    const char* graphics_info = "offline";
    ComputeShader fill, copy;
    ComputeShader depth_load[2], depth_store[2], depth_mask;
    gpu::pipe::Surface cached_z{};
    bool z_dirty = false;
    uint32_t z_loads = 0, z_stores = 0;
    uint32_t arena = 0, psp_status = 0;
    abi::IoRing* ring = nullptr;
    Isa isa = Isa::kGfx103;
    uintptr_t mmio = 0, vram = 0, doorbell = 0;
    uint64_t mc = 0, physical = 0;
    uint32_t bytes = 0, doorbell_bytes = 0, floor = 0;

    // Only the exported aperture can contain client buffers. Firmware,
    // queues and private rendering allocations are above its upper bound.
    bool resident(uint64_t ptr, uint64_t size) const {
        const uintptr_t start = reinterpret_cast<uintptr_t>(base.pixels);
        return start && ptr >= start && ptr - start < base.vram_bytes && size <= base.vram_bytes - (ptr - start);
    }

    uint32_t read(uint32_t dw) const { return mmio_r32(mmio, dw * 4u); }
    void write(uint32_t dw, uint32_t value) const { mmio_w32(mmio, dw * 4u, value); }
    bool wait(uint32_t dw, uint32_t mask, uint32_t value, uint32_t timeout_us) const;
    void delay(uint32_t us) const;

    void invalidate() const {
        constexpr uint32_t kInvalidate = 0xf20 + 0xd1; // HDP_READ_CACHE_INVALIDATE
        write(kInvalidate, 1);
        (void)read(kInvalidate);
    }

    void flush() const {
        // Drain WC stores, then wait for NBIO's HDP memory flush (PF register, not the remapped alias).
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        constexpr uint32_t kFlush = 0xd20 + 0xf7;
        write(kFlush, 0);
        (void)read(kFlush);
    }

    // Downwards from the visible aperture, never into scanout or the firmware carve-out.
    // Private allocations survive a failed firmware boot or a lost queue.
    uint32_t alloc(uint32_t size, uint32_t align) {
        if (!size || size > bytes || !align || (align & (align - 1))) return 0;
        const uint32_t off = (bytes - size) & ~(align - 1);
        if (!off || off < floor) return 0;
        bytes = off;
        return off;
    }
};

const char* attach_compute(Device& d);
void attach_raster(Device& d);

} // namespace fb::rdna
