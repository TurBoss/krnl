// Arm Mali Valhall CSF device: bring-up, GPU memory and address spaces, firmware, command stream queues and fences
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "usr/usr.h"
#include "common/vec.h"
#include "core/util/range_heap.h"
#include "drivers/mali-common/mmu.h"
#include "drivers/mali-valhall/csf.h"
#include "drivers/mali-valhall/regs.h"

namespace fb::valhall {

struct GpuInfo {
    uint32_t gpu_id = 0, l2_features = 0, core_features = 0, tiler_features = 0, mem_features = 0, mmu_features = 0;
    uint32_t as_present = 0, csf_id = 0, thread_max_threads = 0, thread_max_workgroup = 0, thread_features = 0;
    uint32_t texture_features[4]{}, coherency_features = 0;
    uint64_t shader_present = 0, tiler_present = 0, l2_present = 0;
    uint32_t shader_cores() const { return uint32_t(__builtin_popcountll(shader_present)); }
};

// Contiguous DMA memory, at most abi::kDmaAllocMaxPages each
struct Chunk {
    uint8_t* cpu = nullptr;
    uint64_t pa = 0;
    uint32_t bytes = 0;
};

constexpr uint32_t kMapReadOnly = 1u << 0, kMapExec = 1u << 1, kMapUncached = 1u << 2;

// Buffer object: chunks (usr::malloc array) mapped one after another from va
struct Bo {
    uint64_t va = 0, bytes = 0;
    Chunk* chunks = nullptr;
    uint32_t count = 0;
    bool fixed = false; // VA chosen by the caller, not from the heap
    // CPU address of [off, off + n) if it lies in one chunk
    uint8_t* at(uint64_t off, uint64_t n = 1) const {
        for (uint32_t i = 0; i < count; ++i) {
            if (off < chunks[i].bytes) return n <= chunks[i].bytes - off ? chunks[i].cpu + off : nullptr;
            off -= chunks[i].bytes;
        }
        return nullptr;
    }
};

// GPU address space: page tables and free VA
struct Vm {
    mali_common::PageTable pt;
    gpu::RangeHeap va;
    int32_t as = -1;
    bool faulted = false;
};

struct Queue {
    Bo ring, iface; // iface: ring buffer input and output pages in the MCU address space
    uint32_t cs = 0, doorbell = 0;
    uint64_t insert = 0, submitted = 0;
    uint64_t lost = 0; // submissions up to this one failed or were dropped by a reset
};

// Queues of a group (usr::malloc array), trivially copyable so that groups are too
struct Queues {
    Queue* p = nullptr;
    uint32_t n = 0;
    uint32_t size() const { return n; }
    Queue& operator[](uint32_t i) const { return p[i]; }
    Queue* begin() const { return p; }
    Queue* end() const { return p + n; }
};

struct Group {
    uint32_t csg = 0;
    Bo suspend, sync; // sync: one 16-byte object per queue (seqno, status) in the GPU address space
    Queues queues;
    bool running = false, fatal = false;
};

class Device {
public:
    abi::IoRing* ring = nullptr;
    mali_common::Mmio mmio{};
    uint32_t mmio_bytes = 0, clock_hz = 0;
    GpuInfo info{};
    Vm mcu_vm, gpu_vm;
    usr::Vec<Bo> sections; // firmware sections, in the order of the image
    uint8_t* image = nullptr; // kept for reloads after a reset
    size_t image_bytes = 0;
    csf::Image fwimg; // sections of image
    uint32_t iface_version = 0, cs_regs = 0, scoreboards = 0;
    usr::Vec<Group*> groups;
    uint64_t resets = 0, faults = 0;
    // Last MMU fault (AS_FAULTSTATUS, address) and GPU fault (GPU_FAULTSTATUS, address)
    uint32_t mmu_fault_as = 0, mmu_fault_status = 0, gpu_fault_status = 0;
    uint64_t mmu_fault_addr = 0, gpu_fault_addr = 0;
    const char* error = nullptr; // why the last step failed
    // Called by recover() for each queue: submissions hung..last were lost (none when hung > last), ok: running again
    void (*on_reset)(void* ctx, const Group& g, uint32_t q, uint64_t hung, uint64_t last, bool ok) = nullptr;
    void* reset_ctx = nullptr;

    // Bring-up up to the firmware, which comes from load_firmware() or the caller
    bool probe();
    bool reset();
    bool power_l2();
    bool init_vms();
    bool load_firmware(const uint8_t* img, size_t bytes); // takes over img (usr::malloc)
    bool boot();       // MCU start, interfaces, global setup
    bool start();      // all of the above after probe
    bool recover();    // reset after a hang or a fatal error, outstanding work fails
    void shutdown();   // stops the MCU and frees everything

    // Memory
    bool alloc(Vm& vm, uint64_t bytes, uint32_t flags, Bo& out);
    bool alloc_at(Vm& vm, uint64_t va, uint64_t bytes, uint32_t flags, Bo& out); // va outside the heap
    void free(Vm& vm, Bo& bo);
    bool map_pages(Vm& vm, uint64_t va, const uint64_t* pa, size_t count, uint32_t flags);
    void unmap(Vm& vm, uint64_t va, uint64_t bytes);

    // Firmware interfaces
    csf::Block glb_control() const { return block(0); }
    csf::Block glb_in() const { return in_glb; }
    csf::Block glb_out() const { return out_glb; }
    uint32_t group_slots() const { return uint32_t(csg_in.size()); }
    bool glb_request(uint32_t mask, uint32_t timeout_ms); // toggle, ring, wait
    bool ping() { return glb_request(csf::glb::kPing, 100); }

    // Queues and fences
    Group* create_group(uint32_t queues, uint32_t ring_bytes);
    void destroy_group(Group* g);
    // Runs the stream [cs_va, cs_va + cs_bytes) after the earlier ones of the queue; 0 on failure
    uint64_t submit(Group& g, uint32_t q, uint64_t cs_va, uint32_t cs_bytes);
    uint64_t completed(const Group& g, uint32_t q) const;
    bool failed(Group& g, uint32_t q, uint64_t seqno);
    bool wait(Group& g, uint32_t q, uint64_t seqno, uint32_t timeout_ms);
    void poll(); // interrupts: firmware events, MMU and GPU faults
    bool flush_caches();

    uint64_t read_timestamp() const { return mmio.rd64(kGpuTimestampLo); }

private:
    csf::Block in_glb, out_glb;
    usr::Vec<csf::Block> csg_ctl, csg_in, csg_out;
    usr::Vec<csf::Block> cs_ctl, cs_in, cs_out; // group-major: slot * streams + stream
    uint32_t streams = 0;
    uint32_t table_free = 0;
    usr::Vec<Chunk> tables; // blocks of page table pages

    csf::Block block(uint32_t off) const;
    csf::Block mcu_block(uint32_t mcu_va, uint32_t bytes) const;
    bool dma(uint32_t bytes, Chunk& out) const;
    bool back(Vm& vm, uint32_t flags, Bo& bo);
    static bool table_page(void* ctx, mali_common::TablePage& out);
    bool bind(Vm& vm, uint32_t as);
    bool flush_range(Vm& vm, uint64_t va, uint64_t bytes);
    bool as_cmd(uint32_t as, uint32_t cmd);
    bool load_sections(bool all);
    bool mcu_start();
    void mcu_stop();
    bool init_ifaces();
    bool init_global();
    bool start_group(Group& g);
    bool csg_request(uint32_t slot, uint32_t value, uint32_t mask, uint32_t timeout_ms);
    void ring_csg_doorbells(uint32_t mask);
    void process_csg(uint32_t slot);
    uint32_t timer(uint32_t us) const;
    void sleep(uint32_t ms) const;
    uint64_t now_us() const;
};

} // namespace fb::valhall
