// Broadcom V3D device state: power, identification, MMU and interrupts
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "common/hwio.h"
#include "core/util/range_heap.h"
#include "drivers/bcm-v3d/ident.h"
#include "drivers/bcm-v3d/mmu.h"
#include "drivers/bcm-v3d/regs.h"
#include "drivers/bcm-v3d/soc.h"

namespace fb {
struct FbDev;
}

namespace fb::v3d {

// CPU writes to write-combined memory reach the V3D before a later register write starts it; results it wrote
// are read after the register read that reported them (Linux dma_wmb/dma_rmb)
inline void dma_wmb() {
#if defined(__aarch64__)
    asm volatile("dmb oshst" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}
inline void dma_rmb() {
#if defined(__aarch64__)
    asm volatile("dmb oshld" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

// GPU VA below this stays unmapped, so that null addresses fault; the display's memory follows it
constexpr uint64_t kVaBase = pte::kSuperPage;


struct Dma {
    uint8_t* cpu = nullptr;
    uint64_t bus = 0;
    uint64_t bytes = 0;
};

struct Device {
    abi::IoRing* ring = nullptr;
    FbDev* display = nullptr;
    const Soc* soc = nullptr;
    uintptr_t win = 0, pm = 0, mbox = 0;
    uint32_t irq = 0;
    bool irq_claimed = false, powered = false, ready = false;
    Ident id;

    Dma mbox_buf, table_mem, scratch;
    PageTable table;
    uint64_t va_bytes = 0;
    uint64_t display_bytes = 0; // VA from kVaBase on kept for the display memory (FbDev::vram_bytes)
    uint64_t display_bus = 0;   // FbDev::vram_bus mapped there, 0: unmapped
    gpu::RangeHeap va;

    uint32_t resets = 0, mmu_faults = 0, last_fault_id = 0;
    uint64_t last_fault_va = 0;

    uint32_t ver() const { return id.ver; }
    uint32_t hub_rd(uint32_t r) const { return usr::mmio_le_r32(win + r); }
    void hub_wr(uint32_t r, uint32_t v) const { usr::mmio_le_w32(win + r, v); }
    uint32_t core_rd(uint32_t r) const { return usr::mmio_le_r32(win + soc->core0 + r); }
    void core_wr(uint32_t r, uint32_t v) const { usr::mmio_le_w32(win + soc->core0 + r, v); }
    uint64_t now_us() const;
};

bool dma_alloc(abi::IoRing& ring, uint64_t bytes, uint64_t below, Dma& out);
bool power_up(Device& d);
bool power_down(Device& d, bool graceful);
bool hw_init(Device& d);
bool read_ident(Device& d);
bool mmu_init(Device& d, uint64_t ram_bytes);
void mmu_program(Device& d);
bool mmu_flush(Device& d);
void irq_enable(Device& d);
void irq_disable(Device& d);
// Pending core and hub interrupts, acknowledged; MMU faults are recorded
struct Irqs {
    uint32_t core = 0, hub = 0;
};
Irqs irq_service(Device& d);
// Caches before a job reads memory the CPU or another unit wrote
void caches_invalidate(Device& d);
// Caches after a job wrote memory that the CPU reads
bool caches_clean(Device& d);
// Back to the state after mmu_init: jobs in flight are lost
bool reset(Device& d);
void log_ident(const Device& d);

} // namespace fb::v3d
