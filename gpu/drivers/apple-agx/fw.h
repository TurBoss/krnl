// Apple AGX firmware interface: GPU VMs, firmware memory, channels, work queues, stamps and command submission
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Protocol as documented by Asahi Linux drm/asahi (gpu.rs, initdata.rs, channel.rs, event.rs, workqueue.rs,
// buffer.rs, queue/*.rs) and m1n1; structure layouts per firmware version in fwstructs.h.

#pragma once

#include <stdint.h>

#include "drivers/apple-agx/encode.h"
#include "drivers/apple-agx/fwmem.h"
#include "drivers/apple-agx/fwstructs.h"
#include "drivers/apple-agx/hwcfg.h"

namespace fb::apple_agx {

// Reserved memory region with its CPU view
struct Region {
    uint8_t* cpu = nullptr;
    uint64_t pa = 0, bytes = 0;
};

// What the driver found out before the firmware starts
struct BootInfo {
    const ChipInfo* chip = nullptr;
    fw::Ver ver{};
    Region handoff, ttbs, pagetables;
    Region hwdata_a, hwdata_b, globals; // m1n1's initdata blobs (hw-cal-a, hw-cal-b, globals)
    uint32_t num_clusters = 1, cores_per_cluster = 0;
    uint32_t core_masks[3] = {}; // packed, cores_per_cluster bits per cluster (regs.rs:279-293)
    uint64_t vram_pa = 0, vram_bytes = 0; // gpu-srv video memory (the display carveout)
};

// Firmware endpoint messages; RTKit management stays with the caller
struct Link {
    void* ctx = nullptr;
    bool (*send)(void* ctx, uint8_t ep, uint64_t msg) = nullptr;
    // Next application message, false when none waits
    bool (*recv)(void* ctx, uint8_t& ep, uint64_t& msg) = nullptr;
    uint64_t (*sgx_read64)(void* ctx, uint32_t off) = nullptr;
    bool (*crashed)(void* ctx) = nullptr;
};

// GPU VM of gpu-srv (TTB slot 1): code and USC words in the 4 GiB window from kUscBase
namespace uva {
constexpr uint64_t kUscBase = 0x100000000ull, kCode = kUscBase, kCodeTop = 0x180000000ull;
constexpr uint64_t kUscPass = kCodeTop, kUscPassTop = 0x200000000ull;
constexpr uint64_t kPass = 0x200000000ull, kPassTop = 0x400000000ull;
constexpr uint64_t kVram = 0x400000000ull, kVramTop = 0x800000000ull;
constexpr uint64_t kSys = 0x800000000ull, kSysTop = 0x1800000000ull;
constexpr uint64_t kDrv = 0x3000000000ull, kDrvTop = 0x3800000000ull;         // driver objects, GPU only
constexpr uint64_t kDrvPriv = 0x3800000000ull, kDrvPrivTop = 0x4000000000ull; // shared with the firmware, cached
} // namespace uva

constexpr uint32_t kUserSlot = 1;      // TTB slot and ASID of the gpu-srv VM
constexpr uint32_t kQueueId = 1;       // notifier generation, queue uuid and client sequence
constexpr uint32_t kQueuePriority = 2; // PRIORITY[] row and pipe channel (fw/workqueue.rs:114-119)
constexpr uint32_t kWqSize = 0x500;    // work queue ring entries (queue/mod.rs:57)
constexpr uint32_t kNumEvents = 128;   // stamp slots (event.rs:31)
constexpr uint32_t kMaxJobs = 127;     // outstanding submissions (workqueue.rs:64)

// Counters of the firmware's reports
struct FwStats {
    uint32_t faults = 0, timeouts = 0, channel_errors = 0, grows = 0, fw_log = 0, failed = 0;
    uint64_t last_fault_addr = 0;
    uint32_t last_fault_info = 0;
};

class Firmware {
public:
    Firmware() = default;
    Firmware(const Firmware&) = delete;
    Firmware& operator=(const Firmware&) = delete;
    ~Firmware() { release(); }

    // VMs, heaps, channels and initdata; the ASC CPU runs already (handoff). False with why.
    bool init(const Platform& p, const Link& l, const BootInfo& b, const char** why);
    // After RTKit booted and endpoints 0x20/0x21 started: initdata to the firmware (gpu.rs:1233-1253)
    bool start(const char** why);
    void release();

    // RTKit buffer requests of the firmware: mapped in the RTKit range of the firmware VM
    bool rtkit_buf(uint64_t bytes, uint64_t& iova, uint8_t*& cpu);

    // Handles firmware messages and channel contents
    void poll();
    // Between commands: firmware events (GrowTVB, faults) answered without a submit or wait; true when no
    // command is left
    bool service();
    bool lost() const { return lost_; }
    const FwStats& stats() const { return st_; }

    // gpu-srv memory in the user VM
    bool pass_alloc(uint64_t bytes, uint32_t align, bool usc, uint64_t& va, uint8_t*& cpu);
    bool code_alloc(uint64_t bytes, uint64_t& va, uint8_t*& cpu);
    void code_free(uint64_t va);
    uint64_t vram_va(uint64_t off) const;
    uint8_t* cpu(uint64_t off) const;
    bool sys_take(uint64_t bytes, uint64_t& off, uint8_t*& cpu);
    void sys_give(uint64_t off);
    bool sys_map(const uint64_t* bus, uint32_t count, uint32_t page, uint8_t* cpu, uint64_t& off);
    void sys_unmap(uint64_t off);
    uint64_t sys_off_base() const { return sys_off0_; }
    // Firmware memory for the stamps of Timestamp operations: the firmware writes user stamps in its own VM
    // (drm/asahi maps them with KernelMapping, fw/job.rs:146-159)
    bool stamp_take(uint64_t bytes, uint64_t& va, uint8_t*& cpu);
    void stamp_give(uint64_t va, uint64_t bytes);

    // Commands; seq: fence value, passes in order
    bool submit_render(const enc::Pass& p, const enc::PassWords& w, uint64_t& seq, const char** why);
    bool submit_compute(const enc::ComputePass& p, uint64_t& seq, const char** why);
    bool passed(uint64_t seq);
    // False after the timeout: the firmware stopped answering, the device is lost
    bool wait(uint64_t seq, uint32_t timeout_ms = 5000);
    uint64_t last_seq() const { return seq_; }
    uint64_t done_seq() const { return done_; }
    uint32_t pending() const { return static_cast<uint32_t>(subs_.size()); }

    const fw::Layouts& layouts() const { return *L_; }

private:
    enum HeapId : uint8_t { kPriv, kGpuRo, kShared, kSharedRo, kGpuH, kUser, kUserPriv, kUscPassH, kPassH, kCodeH, kHeaps };
    struct Alloc {
        uint64_t va = 0, bytes = 0;
        uint8_t heap = 0;
    };
    struct TxChan {
        fw::Obj state;
        uint8_t* ring = nullptr;
        uint64_t ring_va = 0;
        uint32_t entries = 0, bytes = 0, wptr = 0;
        bool fwctl = false;
    };
    struct RxChan {
        fw::Obj state;
        uint8_t* ring = nullptr;
        uint64_t ring_va = 0;
        uint32_t entries = 0, bytes = 0, rptr = 0;
    };
    struct Wq {
        fw::Obj info, rs;
        uint8_t* ring = nullptr;
        uint64_t ring_va = 0;
        uint32_t pipe = 0, slot = 0, value = 0, wptr = 0;
        uint64_t event_seq = 0;
        bool is_new = true, ran = false;
    };
    struct Sub {
        uint64_t seq = 0;
        uint32_t slot = 0, value = 0, vslot = 0, vvalue = 0; // last stamp, and the vertex one of renders
        bool failed = false, render = false;
        bool hit(uint32_t sl, uint32_t v) const;
        gpu::Vec<Alloc> allocs;
    };
    struct SysMap {
        uint64_t va = 0, bytes = 0;
        uint8_t* cpu = nullptr;
        DmaBuf* buf = nullptr; // nullptr: pages of the caller
    };

    // Memory
    bool kalloc(HeapId h, uint64_t bytes, fw::Obj& o, const fw::Schema* s = nullptr, uint32_t align = 0x80);
    bool kalloc_raw(HeapId h, uint64_t bytes, uint32_t align, uint8_t*& cpu, uint64_t& va);
    bool sub_alloc(HeapId h, const fw::Schema* s, uint64_t bytes, uint32_t align, fw::Obj& o);
    void free_alloc(const Alloc& a);
    void collect_garbage(bool force);
    bool iomap(const hw::IoMap& m, fw::Obj iom);
    bool map_mmio(uint64_t pa, uint64_t bytes, uat::Prot prot, uint64_t& iova);
    // Firmware structures
    bool init_vms(const char** why);
    bool init_heaps(const char** why);
    bool init_channels(const char** why);
    bool init_data(const char** why);
    bool init_queue(const char** why);
    bool tx_init(TxChan& c, uint32_t entries, uint32_t bytes, bool ring_shared, bool fwctl);
    bool rx_init(RxChan& c, uint32_t subs, uint32_t entries, uint32_t bytes);
    bool tx_put(TxChan& c, const uint8_t* msg, uint32_t bytes, uint32_t& token);
    bool tx_wait(TxChan& c, uint32_t token, uint32_t timeout_ms);
    bool doorbell(uint32_t channel);
    bool devctrl(const uint8_t* msg, uint32_t bytes, bool wait);
    bool flush_fw_cache();
    // Completion and faults
    void drain_events();
    void drain_logs();
    void handle_event(const uint8_t* m);
    void handle_fault(bool timeout, int32_t slot);
    void mark_pending_stamps();
    void recover();
    void retire();
    void declare_lost(const char* why);
    uint32_t stamp(uint32_t slot) const;
    // Commands
    uint32_t next_value(Wq& q) const { return q.value + 0x100; }
    bool kick(Wq& q, uint64_t cmd_va);
    bool barrier(Sub& s, const Wq& waiter_q, const Wq& on, uint32_t value, uint32_t type, uint32_t stamp_self,
                 uint64_t& va);
    bool tvb_grow(uint32_t blocks, bool rebind);
    bool tvb_init();
    void fill_meta(const fw::Obj& meta, const Wq& q, uint32_t value, bool flush);
    void fill_encoder_params(const fw::Obj& ep);
    bool begin_submit(const char** why);
    void abort_submit();
    bool finish_submit(Sub& s, uint64_t& seq);
    uint64_t cp_end(const enc::ComputePass& p) const;

    Platform p_{};
    Link link_{};
    BootInfo b_{};
    const hw::ChipFw* cfw_ = nullptr;
    fw::Layouts* L_ = nullptr;
    TablePool pool_;
    uat::PageTable kpt_, klower_, uvm_;
    uat::Handoff ho_;
    Heap heaps_[kHeaps];
    bool cached_[kHeaps] = {};
    uint64_t mmio_next_ = 0, rtkit_next_ = 0;
    gpu::Vec<DmaBuf*> fixed_; // buffer manager control, dummy page, RTKit buffers, MMIO-less DMA
    bool ready_ = false, started_ = false, lost_ = false;
    FwStats st_{};

    TxChan pipes_[4][3], devctrl_, fwctl_;
    RxChan event_, fwlog_, ktrace_, stats_;
    uint8_t* fwlog_payload_ = nullptr;
    uint64_t fwlog_payload_va_ = 0;
    uint32_t fwlog_rptr_[6] = {};
    fw::Obj initdata_, rtptrs_, fwstatus_, globals_, hwdata_a_, hwdata_b_, stats_vtx_, stats_frag_, stats_comp_;
    uint8_t* stamps_ = nullptr;
    uint64_t stamps_va_ = 0, fw_stamps_va_ = 0;

    fw::Obj ctxdata_, nlist_, threshold_, notifier_;
    Wq wq_[3]; // vertex, fragment, compute
    uint64_t counter_ = 0;
    uint64_t threshold_value_ = 0;

    // TVB buffer manager (buffer.rs), slot 0
    fw::Obj bm_info_, bm_ctl_, bm_counter_, bm_stats_, kbuf_;
    uint8_t* page_list_ = nullptr;
    uint8_t* block_list_ = nullptr;
    gpu::Vec<uint64_t> blocks_;
    uint32_t max_blocks_ = 0, max_pages_ = 0, max_blocks_nomemless_ = 0;
    bool bm_rebind_ = true;
    uint64_t tpc_va_ = 0, tpc_bytes_ = 0;

    // Spill stacks per stage (vertex, fragment, compute) and the helper program handing them out (scratch.h)
    struct Stack {
        uint64_t va = 0, bytes = 0, base = 0; // allocation, base: the layout's start
        uint32_t dwords = 0;
    };
    enum StackStage : uint8_t { kStackVs, kStackFs, kStackCs, kStackStages };
    Stack stacks_[kStackStages];
    uint64_t helper_va_ = 0;
    gpu::Vec<uint32_t> cluster_masks_;
    bool stack_for(StackStage st, uint32_t dwords, uint64_t& base, const char** why);
    // Helper fields of a command: program word, its argument and the configuration (agx_pipe.c:1412-1421)
    uint32_t helper_word() const { return static_cast<uint32_t>(helper_va_ - uva::kUscBase) | 1u; }

    gpu::Vec<Alloc> pending_allocs_; // pass memory since the previous submit
    gpu::Vec<Sub*> subs_;
    Sub* cur_ = nullptr; // submission being built
    gpu::Vec<Alloc> code_;
    gpu::Vec<Alloc> garbage_;
    uint64_t garbage_bytes_ = 0;
    gpu::Vec<SysMap> sys_;
    gpu::RangeHeap sys_va_;
    uint64_t sys_off0_ = 0, vram_phase_ = 0;
    uint64_t seq_ = 0, done_ = 0;
};

} // namespace fb::apple_agx
