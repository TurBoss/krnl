// Vivante GC device: reset, identification, MMU, front end ring and events
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "common/hwio.h"
#include "core/util/range_heap.h"
#include "drivers/vivante-gc/cmd.h"
#include "drivers/vivante-gc/hwdb.h"
#include "drivers/vivante-gc/mmu.h"

namespace fb {
struct FbDev;
}

namespace fb::viv {

// Contiguous memory the CPU maps write-combining
struct Dma {
    uint8_t* cpu = nullptr;
    uint64_t bus = 0;
    uint64_t bytes = 0;
};

// Events of the FE: interrupt bits 0 to 29, one per submit in flight (Linux ETNA_NR_EVENTS is 30)
constexpr uint32_t kEvents = 30;

struct Device {
    abi::IoRing* ring = nullptr;
    uintptr_t mmio = 0;
    uint32_t irq = 0;
    bool irq_claimed = false, ready = false, lost = false;
    Ident id;
    uint32_t wait_cycles = 200; // FE polling delay of the idle loop (Linux fe_waitcycles without a known clock)

    // Version 1: GPU addresses below 2 GiB are bus addresses minus memory_base (the linear window)
    uint64_t memory_base = 0;
    Dma safe, v1_table, ring_mem;
    MmuV1 v1;
    MmuV2 v2;
    gpu::Vec<Dma> table_pages; // MMUv2 table pages
    gpu::RangeHeap va;
    Ring fe;
    uint32_t ring_gpu = 0;
    bool tlb_dirty = false; // mappings changed since the last submit
    FbDev* fbdev = nullptr; // told of resets (FbDev::gpu_reset) once the pipe hooks are attached

    // Submits are numbered from 1; event i belongs to submit ev_seq[i]
    uint64_t next_seq = 1, done_seq = 0;
    uint64_t ev_seq[kEvents] = {};
    uint32_t last_dma = 0;
    uint64_t last_progress_us = 0;
    uint32_t mmu_faults = 0, last_fault_status = 0, last_fault_addr = 0, axi_errors = 0;

    uint32_t rd(uint32_t r) const { return usr::mmio_le_r32(mmio + r); }
    void wr(uint32_t r, uint32_t v) const { usr::mmio_le_w32(mmio + r, v); }
    // End of the bus addresses the FE reads commands from: the linear window of MMUv1, any MMUv2 page below 4 GiB
    uint64_t fe_limit() const {
        const uint64_t win = memory_base + (uint64_t{1} << 31), g4 = uint64_t{1} << 32;
        return id.mmu_version() == 1 && win < g4 ? win : g4;
    }
    uint32_t prd(uint32_t r) const { return rd(id.power_reg(r)); }
    void pwr(uint32_t r, uint32_t v) const { wr(id.power_reg(r), v), (void)rd(id.power_reg(r)); }
    uint64_t now_us() const;
    // GPU address the FE reads contiguous memory at: the linear window on version 1, the MMU on version 2
    bool fe_addr(const Dma& m, uint32_t& gpu);
};

bool dma_alloc(abi::IoRing& ring, uint64_t bytes, uint64_t below, Dma& out);
bool identify(Device& d);
bool reset(Device& d);
void hw_init(Device& d);
bool mmu_init(Device& d);
// MMU and FE after a reset: the FE loops on the ring's WAIT
bool start(Device& d);
// Queues cmd_words words at cmd_gpu (cmd_cpu its CPU view), whose last two words take the LINK back; 0 when full
uint64_t submit(Device& d, uint32_t* cmd_cpu, uint32_t cmd_gpu, uint32_t cmd_words);
// Completed events and faults; checks for a GPU that stopped making progress
void progress(Device& d);
bool passed(const Device& d, uint64_t seq);
bool wait(Device& d, uint64_t seq, uint64_t timeout_us);
// Back to a running idle loop after a hang; work in flight is lost
bool recover(Device& d, const char* why);
void log_ident(const Device& d);

} // namespace fb::viv
