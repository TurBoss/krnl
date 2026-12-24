// Apple AGX firmware commands: work queues, TVB buffer manager, render (TA + 3D) and compute submissions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Field values as drm/asahi queue/render.rs, queue/compute.rs, queue/mod.rs and buffer.rs fill them from the uAPI,
// which Mesa agx_pipe.c:1225-1430 fills from the same encoder state that enc::PassWords carries.

#include "drivers/apple-agx/fw.h"
#include "drivers/apple-agx/scratch.h"

#include "abi/endian.h"
#include "common/mem.h"

namespace fb::apple_agx {

using namespace fw;

namespace {

bool fail(const char** why, const char* w) {
    if (why) *why = w;
    return false;
}

constexpr uint64_t div_up(uint64_t a, uint64_t b) { return (a + b - 1) / b; }
constexpr uint64_t align_up(uint64_t a, uint64_t b) { return (a + b - 1) / b * b; }

// TVB buffer manager (buffer.rs:62-69, 333-339)
constexpr uint32_t kBmBlock = 0x20000, kBmPagesPerBlock = 4, kBmPageShift = 15;
constexpr uint64_t kBmMaxSize = 862322688;
constexpr uint32_t kBmInitialBlocks = 8; // asahi.rs initial_tvb_size
constexpr uint32_t kUserAlign = 0x8000;  // per-VM allocators (file.rs:394-442)

// Barrier types (queue/mod.rs:344-362, 804-841)
constexpr uint32_t kBarrierInternal = 0, kBarrierQueue = 1;
constexpr uint32_t kBarrierQueueUuid = 0xffffbbbb;
constexpr uint32_t kIspCtlDbiasIsInt = 1u << 18; // DRM_ASAHI_RENDER_DBIAS_IS_INT, the hardware bit (render.rs:447-449)

void reg(const Obj& ra, uint32_t& n, uint32_t number, uint64_t value) {
    const Obj r = ra.sub(RegisterArray::registers, n++);
    r.u32(Register::number, number);
    r.u64(Register::value, value);
}

void reg_finish(const Obj& ra, uint32_t n) {
    ra.u64(RegisterArray::addr, ra.va(RegisterArray::registers));
    ra.u16(RegisterArray::count, static_cast<uint16_t>(n));
    ra.u16(RegisterArray::length, static_cast<uint16_t>(n * ra.l->elem[RegisterArray::registers]));
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------
// Queue (queue/mod.rs:461-514, workqueue.rs:640-746)

bool Firmware::init_queue(const char** why) {
    if (!kalloc(kShared, 0, ctxdata_, &GpuContextData::kSchema) || !kalloc(kShared, 0, nlist_, &NotifierList::kSchema) ||
        !kalloc(kShared, 0, threshold_, &Threshold::kSchema) || !kalloc(kPriv, 0, notifier_, &Notifier::kSchema))
        return fail(why, "out of memory");
    // fw/workqueue.rs:48-70
    ctxdata_.u8(GpuContextData::unk_0, 0xff);
    ctxdata_.u8(GpuContextData::unk_1, 0xff);
    ctxdata_.u8(GpuContextData::unk_5, 1);
    ctxdata_.u8(GpuContextData::unk_1e, 0xff);
    ctxdata_.u8(GpuContextData::unk_23, 2);
    // fw/event.rs:17-89: an empty list points at itself
    nlist_.sub(NotifierList::list_head).u64(LinkedListHead::next, nlist_.va(NotifierList::list_head));
    notifier_.u64(Notifier::threshold, threshold_.gpu);
    notifier_.u32(Notifier::generation, kQueueId);
    notifier_.u32(Notifier::unk_10, 0x50);
    notifier_.sub(Notifier::state).fill(NotifierState::unk_buf, 0xff);

    const Layout* pl = L_->get(Priority::kSchema);
    if (!pl) return fail(why, "out of memory");
    // fw/workqueue.rs:114-119
    const uint64_t prio[4][6] = {{0, 0, 0xffffffffffff0000ull, 1, 0, 1},
                                 {1, 1, 0xffffffff00000000ull, 0, 0, 0},
                                 {2, 2, 0xffff000000000000ull, 0, 0, 2},
                                 {3, 3, 0, 0, 0, 3}};
    const uint32_t pipes[3] = {kPipeVertex, kPipeFragment, kPipeCompute};
    for (uint32_t i = 0; i < 3; ++i) {
        Wq& q = wq_[i];
        uint8_t* cpu = nullptr;
        uint64_t gpu_buf = 0;
        if (!kalloc(kShared, 0, q.rs, &RingState::kSchema) ||
            !kalloc_raw(kShared, uint64_t{kWqSize} * 8, 0x100, q.ring, q.ring_va) ||
            !kalloc_raw(kPriv, 0x2c18, 0x100, cpu, gpu_buf) || !kalloc(kPriv, 0, q.info, &QueueInfo::kSchema))
            return fail(why, "out of memory");
        q.rs.u32(RingState::rb_size, kWqSize);
        q.info.u64(QueueInfo::state, q.rs.gpu);
        q.info.u64(QueueInfo::ring, q.ring_va);
        q.info.u64(QueueInfo::notifier_list, nlist_.gpu);
        q.info.u64(QueueInfo::gpu_buf, gpu_buf);
        q.info.u32(QueueInfo::event_id, 0xFFFFFFFFu);
        const Obj pr = q.info.sub(QueueInfo::priority);
        const uint64_t* row = prio[kQueuePriority];
        const bool comp = pipes[i] == kPipeCompute; // compute: no preemption (workqueue.rs:656-660)
        pr.u32(Priority::p0, comp ? 0 : static_cast<uint32_t>(row[0]));
        pr.u32(Priority::p1, static_cast<uint32_t>(row[1]));
        pr.u64(Priority::p2, row[2]);
        pr.u32(Priority::p3, static_cast<uint32_t>(row[3]));
        pr.u32(Priority::p4, static_cast<uint32_t>(row[4]));
        pr.u32(Priority::p5, comp ? 1 : static_cast<uint32_t>(row[5]));
        q.info.u32(QueueInfo::unk_4c, 0xFFFFFFFFu);
        q.info.u32(QueueInfo::uuid, kQueueId);
        q.info.u32(QueueInfo::unk_54, 0xFFFFFFFFu);
        q.info.u64(QueueInfo::gpu_context, ctxdata_.gpu);
        q.pipe = pipes[i];
        q.slot = i;
        q.value = q.slot << 24; // the slot's stamp starts there (event.rs:150-165)
    }
    return tvb_init();
}

bool Firmware::kick(Wq& q, uint64_t) {
    // The ring holds commands since the last kick; the firmware runs up to wptr (workqueue.rs:506-535)
    q.rs.u32(RingState::cpu_wptr, q.wptr);
    Obj m;
    gpu::Vec<uint8_t> buf;
    m.l = L_->get(RunWorkQueueMsg::kSchema);
    if (!m.l || !buf.resize(m.l->size)) return false;
    m.cpu = buf.data();
    m.u32(RunWorkQueueMsg::pipe_type, q.pipe);
    m.u64(RunWorkQueueMsg::work_queue, q.info.gpu);
    m.u32(RunWorkQueueMsg::wptr, q.wptr);
    m.u32(RunWorkQueueMsg::event_slot, q.slot);
    m.u8(RunWorkQueueMsg::is_new, q.is_new ? 1 : 0);
    uint32_t token = 0;
    if (!tx_put(pipes_[kQueuePriority][q.pipe], buf.data(), m.l->size, token)) return false;
    q.is_new = false;
    return doorbell(q.pipe | (kQueuePriority << 2)); // gpu.rs:1133-1136
}

namespace {
bool ring_push(uint8_t* ring, uint64_t& wptr_u, uint32_t doneptr, uint64_t va) {
    const uint32_t wptr = static_cast<uint32_t>(wptr_u);
    const uint32_t next = (wptr + 1) % kWqSize;
    if (next == doneptr) return false;
    abi::wr_le64(ring + uint64_t{wptr} * 8, va);
    wptr_u = next;
    return true;
}

// Stamp of the firmware at its place in the microsequence into the command's user pointers (microseq.rs:117-123,
// 153-170; queue/render.rs:1025-1061); start: bit 31
void timestamp_op(const Obj& t, bool start, const Obj& cmd_ts, const Obj& user_ts, uint64_t command_time, uint64_t unk_ts,
                  uint64_t work_queue) {
    t.u32(Timestamp::header, kOpTimestamp | (start ? 1u << 31 : 0u));
    t.u64(Timestamp::command_time, command_time);
    t.u64(Timestamp::ts_pointers, cmd_ts.gpu);
    t.u64(Timestamp::update_ts, cmd_ts.va(start ? TimestampPointers::start_addr : TimestampPointers::end_addr));
    t.u64(Timestamp::work_queue, work_queue);
    t.u64(Timestamp::user_ts_pointers, user_ts.gpu);
    t.u64(Timestamp::unk_ts, unk_ts);
}
} // namespace

bool Firmware::barrier(Sub& s, const Wq& waiter, const Wq& on, uint32_t value, uint32_t type, uint32_t stamp_self,
                       uint64_t& va) {
    (void)waiter;
    Obj b;
    if (!sub_alloc(kPriv, &Barrier::kSchema, 0, 0x80, b)) return false;
    (void)s;
    b.u32(Barrier::tag, kBarrier);
    b.u64(Barrier::wait_stamp, fw_stamps_va_ + on.slot * 4);
    b.u32(Barrier::wait_value, value);
    b.u32(Barrier::wait_slot, on.slot);
    b.u32(Barrier::stamp_self, stamp_self);
    b.u32(Barrier::uuid, type == kBarrierQueue ? kBarrierQueueUuid : 0);
    b.u32(Barrier::internal_barrier_type, type);
    va = b.gpu;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// TVB buffer manager (buffer.rs:324-541)

bool Firmware::tvb_init() {
    max_blocks_ = static_cast<uint32_t>(kBmMaxSize / kBmBlock);
    max_pages_ = max_blocks_ * kBmPagesPerBlock;
    max_blocks_nomemless_ = max_blocks_ / 3;
    uint64_t pl_va = 0, bl_va = 0;
    if (!kalloc(kPriv, 0, bm_info_, &BmInfo::kSchema) || !kalloc(kShared, 0, bm_ctl_, &BlockControl::kSchema) ||
        !kalloc(kShared, 0, bm_counter_, &BmCounter::kSchema) || !kalloc(kShared, 0, bm_stats_, &BmStats::kSchema) ||
        !kalloc(kShared, 0x40, kbuf_) ||
        !kalloc_raw(kUserPriv, uint64_t{max_pages_} * 4, kUserAlign, page_list_, pl_va) ||
        !kalloc_raw(kUserPriv, uint64_t{max_blocks_} * 8, kUserAlign, block_list_, bl_va))
        return false;
    bm_stats_.u32(BmStats::reset, 1);
    const Obj& i = bm_info_;
    i.u32(BmInfo::cur_id, 0xFFFFFFFFu);
    i.u64(BmInfo::page_list, pl_va);
    i.u32(BmInfo::page_list_size, 4 * max_pages_);
    i.u32(BmInfo::max_blocks, max_blocks_);
    i.u64(BmInfo::block_list, bl_va);
    i.u64(BmInfo::block_ctl, bm_ctl_.gpu);
    i.u32(BmInfo::block_size, kBmBlock);
    i.u64(BmInfo::counter, bm_counter_.gpu);
    i.u32(BmInfo::unk_80, 1);
    i.u32(BmInfo::max_pages, max_pages_);
    i.u32(BmInfo::max_pages_nomemless, max_blocks_nomemless_ * kBmPagesPerBlock);
    return tvb_grow(kBmInitialBlocks, true);
}

bool Firmware::tvb_grow(uint32_t blocks, bool rebind) {
    const uint32_t cur = static_cast<uint32_t>(blocks_.size());
    if (blocks <= cur) return true;
    if (blocks > max_blocks_) return false;
    for (uint32_t b = cur; b < blocks; ++b) {
        uint8_t* cpu = nullptr;
        uint64_t va = 0;
        if (!kalloc_raw(kUser, kBmBlock, kUserAlign, cpu, va) || !blocks_.push(va)) return false;
        const uint32_t page = static_cast<uint32_t>(va >> kBmPageShift);
        abi::wr_le32(block_list_ + uint64_t{b} * 8, page);
        for (uint32_t j = 0; j < kBmPagesPerBlock; ++j)
            abi::wr_le32(page_list_ + (uint64_t{b} * kBmPagesPerBlock + j) * 4, page + j);
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    bm_ctl_.u32(BlockControl::total, blocks);
    bm_ctl_.u32(BlockControl::wptr, blocks);
    // Only an idle buffer manager is ours to update; otherwise InitBuffer brings the counts (buffer.rs:527-538)
    bool scenes = false;
    for (const Sub* s : subs_) scenes |= s->render;
    if (!scenes) {
        bm_info_.u32(BmInfo::page_count, blocks * kBmPagesPerBlock);
        bm_info_.u32(BmInfo::block_count, blocks);
        bm_info_.u32(BmInfo::last_page, blocks * kBmPagesPerBlock - 1);
    }
    bm_rebind_ |= rebind;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// gpu-srv memory

bool Firmware::sub_alloc(HeapId h, const Schema* s, uint64_t bytes, uint32_t align, Obj& o) {
    if (!cur_ || !kalloc(h, bytes, o, s, align)) return false;
    const uint64_t size = s ? o.l->size : bytes;
    if (!cur_->allocs.push(Alloc{o.gpu, size, h})) {
        heaps_[h].free(o.gpu, size);
        return false;
    }
    return true;
}

bool Firmware::pass_alloc(uint64_t bytes, uint32_t align, bool usc, uint64_t& va, uint8_t*& cpu) {
    if (!ready_ || lost_ || !bytes) return false;
    const HeapId h = usc ? kUscPassH : kPassH;
    if (align < 256) align = 256;
    if (!kalloc_raw(h, bytes, align, cpu, va)) return false;
    if (!pending_allocs_.push(Alloc{va, bytes, h})) {
        heaps_[h].free(va, bytes);
        return false;
    }
    return true;
}

bool Firmware::code_alloc(uint64_t bytes, uint64_t& va, uint8_t*& cpu) {
    if (!ready_ || !bytes) return false;
    if (!kalloc_raw(kCodeH, bytes, 128, cpu, va)) return false;
    if (code_.push(Alloc{va, bytes, kCodeH})) return true;
    heaps_[kCodeH].free(va, bytes);
    return false;
}

void Firmware::code_free(uint64_t va) {
    for (size_t i = 0; i < code_.size(); ++i)
        if (code_[i].va == va) {
            heaps_[kCodeH].free(va, code_[i].bytes);
            code_[i] = code_.back();
            code_.pop();
            return;
        }
}

// Before begin_submit: a replaced stack stays until this submission retires, earlier ones of the stage may use it
bool Firmware::stack_for(StackStage st, uint32_t dwords, uint64_t& base, const char** why) {
    if (!ready_ || lost_) return fail(why, "GPU lost");
    if (!helper_va_) {
        gpu::Vec<uint8_t> code;
        uint8_t* cpu = nullptr;
        if (!scratch::helper_program(code) || !code_alloc(code.size(), helper_va_, cpu)) return helper_va_ = 0, fail(why, "helper program");
        __builtin_memcpy(cpu, code.data(), code.size());
    }
    Stack& k = stacks_[st];
    if (dwords <= k.dwords) return base = k.base, true;
    if (cluster_masks_.empty() &&
        !scratch::unpack_masks(b_.core_masks, 3, b_.num_clusters, b_.cores_per_cluster, cluster_masks_))
        return fail(why, "core masks");
    const scratch::Cores c{b_.num_clusters, b_.cores_per_cluster, cluster_masks_.data()};
    scratch::Layout l;
    if (!scratch::layout(dwords, c, l)) return fail(why, "spill stack size");
    if (k.va && !pending_allocs_.push(Alloc{k.va, k.bytes, kUser})) return fail(why, "out of memory");
    k = {};
    // Blocks aligned to their size, as agx_scratch.c:108-115 allocates them
    const uint32_t align = l.block_bytes < Heap::kMaxAlign ? l.block_bytes : Heap::kMaxAlign;
    const uint64_t bytes = l.bytes + (l.block_bytes - align);
    uint8_t* cpu = nullptr;
    uint64_t va = 0;
    if (!kalloc_raw(kUser, bytes, align, cpu, va)) return fail(why, "spill stack memory");
    const uint64_t b = align_up(va, l.block_bytes);
    scratch::fill(l, c, cpu + (b - va), b);
    k = {va, bytes, b, l.dwords};
    base = b;
    return true;
}

uint64_t Firmware::cp_end(const enc::ComputePass& p) const {
    uint64_t va = 0;
    return heaps_[kPassH].va_of(p.tail, va) ? va : 0;
}

uint64_t Firmware::vram_va(uint64_t off) const {
    if (off < b_.vram_bytes) return uva::kVram + vram_phase_ + off;
    return off >= sys_off0_ ? uva::kSys + (off - sys_off0_) : 0;
}

uint8_t* Firmware::cpu(uint64_t off) const {
    if (off < sys_off0_) return nullptr; // video memory: the display driver's mapping
    const uint64_t va = uva::kSys + (off - sys_off0_);
    for (const SysMap& m : sys_)
        if (va >= m.va && va < m.va + m.bytes) return m.cpu + (va - m.va);
    return nullptr;
}

bool Firmware::stamp_take(uint64_t bytes, uint64_t& va, uint8_t*& cpu) {
    return ready_ && !lost_ && bytes && kalloc_raw(kShared, bytes, 0x80, cpu, va);
}
void Firmware::stamp_give(uint64_t va, uint64_t bytes) { free_alloc(Alloc{va, bytes, kShared}); }

bool Firmware::sys_take(uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
    if (!ready_ || lost_ || !bytes) return false;
    bytes = align_up(bytes, uat::kPage);
    const uint64_t va = sys_va_.alloc(bytes, uat::kPage);
    if (!va) return false;
    auto* b = usr::make<DmaBuf>();
    bool ok = b && p_.dma_alloc(p_.ctx, bytes, false, *b) && b->pages.size() == bytes / uat::kPage &&
              uvm_.map_pages(va, b->pages.data(), b->pages.size(), uat::kGpuSharedRw) &&
              sys_.push(SysMap{va, bytes, b->cpu, b});
    if (!ok) {
        uvm_.unmap(va, bytes);
        if (b && b->cpu) p_.dma_free(p_.ctx, *b);
        usr::destroy(b);
        sys_va_.release(va, bytes);
        return false;
    }
    off = sys_off0_ + (va - uva::kSys);
    cpu = b->cpu;
    return true;
}

void Firmware::sys_give(uint64_t off) {
    if (off < sys_off0_) return;
    const uint64_t va = uva::kSys + (off - sys_off0_);
    for (size_t i = 0; i < sys_.size(); ++i) {
        SysMap& m = sys_[i];
        if (m.va != va) continue;
        uvm_.unmap(m.va, m.bytes);
        if (p_.tlbi) p_.tlbi(p_.ctx, kUserSlot, m.va, m.bytes);
        if (m.buf) {
            p_.dma_free(p_.ctx, *m.buf);
            usr::destroy(m.buf);
        }
        sys_va_.release(m.va, m.bytes);
        sys_[i] = sys_.back();
        sys_.pop();
        return;
    }
}

// Pages of a shared buffer: the UAT needs physically contiguous, aligned 16 KiB pages
bool Firmware::sys_map(const uint64_t* bus, uint32_t count, uint32_t page, uint8_t* cpu, uint64_t& off) {
    if (!ready_ || lost_ || !bus || !count || !page || (page & (page - 1)) || page > uat::kPage) return false;
    const uint64_t bytes = uint64_t{count} * page;
    const uint32_t per = static_cast<uint32_t>(uat::kPage / page);
    if (bytes % uat::kPage) return false;
    gpu::Vec<uint64_t> pages;
    for (uint32_t i = 0; i < count; i += per) {
        if (bus[i] & uat::kPageMask) return false;
        for (uint32_t j = 1; j < per; ++j)
            if (bus[i + j] != bus[i] + uint64_t{j} * page) return false;
        if (!pages.push(bus[i])) return false;
    }
    const uint64_t va = sys_va_.alloc(bytes, uat::kPage);
    if (!va) return false;
    if (!uvm_.map_pages(va, pages.data(), pages.size(), uat::kGpuSharedRw) || !sys_.push(SysMap{va, bytes, cpu, nullptr})) {
        uvm_.unmap(va, bytes);
        sys_va_.release(va, bytes);
        return false;
    }
    off = sys_off0_ + (va - uva::kSys);
    return true;
}

void Firmware::sys_unmap(uint64_t off) { sys_give(off); }

// ---------------------------------------------------------------------------------------------------------------
// Commands

void Firmware::fill_meta(const Obj& m, const Wq& q, uint32_t value, bool flush) {
    m.u64(JobMeta::stamp, stamps_va_ + q.slot * 4);
    m.u64(JobMeta::fw_stamp, fw_stamps_va_ + q.slot * 4);
    m.u32(JobMeta::stamp_value, value);
    m.u32(JobMeta::stamp_slot, q.slot);
    m.u32(JobMeta::flush_stamps, flush ? 1 : 0);
    m.u32(JobMeta::event_seq, static_cast<uint32_t>(q.event_seq));
}

// No sampler heap: the encoder binds samplers in the USC words (job.rs:35-45)
void Firmware::fill_encoder_params(const Obj& ep) {
    ep.u32(EncoderParams::unk_mask, 0xffffffffu);
    ep.u32(EncoderParams::sampler_max, 1);
}

bool Firmware::begin_submit(const char** why) {
    if (!ready_ || !started_ || lost_) return fail(why, "GPU lost");
    poll();
    // At most kMaxJobs event values outstanding per work queue (workqueue.rs:64, 617-633)
    while (subs_.size() >= kMaxJobs)
        if (!wait(subs_[0]->seq)) return fail(why, "GPU lost");
    collect_garbage(false);
    cur_ = usr::make<Sub>();
    if (!cur_) return fail(why, "out of memory");
    for (const Alloc& a : pending_allocs_)
        if (!cur_->allocs.push(a)) {
            usr::destroy(cur_);
            cur_ = nullptr;
            return fail(why, "out of memory");
        }
    return true;
}

void Firmware::abort_submit() {
    if (!cur_) return;
    // Pass memory stays pending for the next try; command objects go back
    for (size_t i = pending_allocs_.size(); i < cur_->allocs.size(); ++i) free_alloc(cur_->allocs[i]);
    cur_->allocs.reset();
    usr::destroy(cur_);
    cur_ = nullptr;
}

bool Firmware::finish_submit(Sub& s, uint64_t& seq) {
    if (!subs_.push(&s)) return false;
    pending_allocs_.clear();
    cur_ = nullptr;
    s.seq = seq = ++seq_;
    // Keeps the GPU powered while work is queued (gpu.rs:1142-1155, 1254-1265)
    globals_.u32(Globals::idle_off_delay_ms, 2);
    globals_.u32(Globals::pending_submissions, globals_.r32(Globals::pending_submissions) + 1);
    return doorbell(kDoorbellKickFw);
}

bool Firmware::submit_render(const enc::Pass& p, const enc::PassWords& w, uint64_t& seq, const char** why) {
    if (!p.width || !p.height || p.width > 16384 || p.height > 16384) return fail(why, "render size");
    if (w.samples != 1 && w.samples != 2 && w.samples != 4) return fail(why, "sample count");
    const bool g13 = b_.ver.g == G::k13, g14x = b_.ver.g == G::k14x, v13 = b_.ver.v >= V::k13_0b4;

    if (!p.layers || p.layers > enc::kMaxLayers) return fail(why, "render layers");
    // Tiling (queue/render.rs:46-181, 369-452), per layer; no vertex clustering
    const uint32_t layers = p.layers;
    const uint32_t tile_px = p.tib.tile_px;
    const uint32_t uw = tile_px >= 32 * 16 ? 32 : 16, uh = tile_px <= 32 * 16 ? 16 : 32; // agx_tilebuffer.h:65-66
    const uint64_t tiles_x = div_up(p.width, 32), tiles_y = div_up(p.height, 32), tiles = tiles_x * tiles_y;
    const uint64_t upt_x = 32 / uw, upt_y = 32 / uh, upt = upt_x * upt_y;
    const uint64_t tpm_x = align_up(div_up(tiles_x, 4), 4), tpm_y = align_up(div_up(tiles_y, 4), 4);
    const uint64_t tpm = tpm_x * tpm_y;
    const uint64_t rgn_size = align_up(5 * tpm * upt, 4) / 4;
    const uint64_t tilemap_size = 4 * rgn_size * 16 * layers;
    const uint64_t tpc_stride = 8 * upt * tpm / 4;
    const uint64_t tpc_size = 4 * tpc_stride * 16 * layers;
    const uint64_t layermeta_size = layers > 1 ? 0x100 : 0;
    const uint64_t min_blocks = align_up(div_up(tiles, 128), 8);
    const uint64_t upm_x = tpm_x * upt_x, upm_y = tpm_y * upt_y;
    const uint32_t samples_log2 = w.samples == 4 ? 2 : w.samples == 2 ? 1 : 0;
    const uint32_t utile_config = ((uw / 16) << 12) | ((uh / 16) << 14) | samples_log2;
    const uint32_t tib_blocks = static_cast<uint32_t>(div_up(uint64_t{w.sample_bytes} * uw * uh << samples_log2, 2048));
    const uint32_t tile_config = 0x280 | (layers > 1 ? 1 : 0) | (w.process_empty_tiles ? 0x10000 : 0);
    const uint32_t te_screen = static_cast<uint32_t>(((tiles_y - 1) << 12) | (tiles_x - 1));
    const uint32_t te_mtile1 = static_cast<uint32_t>(3 * tpm_x | (2 * tpm_x << 9) | (tpm_x << 18));
    const uint32_t te_mtile2 = static_cast<uint32_t>(3 * tpm_y | (2 * tpm_y << 9) | (tpm_y << 18));
    const uint32_t unk_28 = layers > 1 ? 0xe000 | (layers - 1) : 0x8000;
    const uint64_t frg_tilecfg = 0x36011 | ((tiles_x - 1) << 44) | ((tiles_y - 1) << 53) | 0x2000000000ull |
                                 (layers > 1 ? 0x100000000ull : 0) | (uint64_t{utile_config & 0xf000} << 28);
    const uint32_t g14_unk = b_.ver.g != G::k13 ? 0x4040404 : 0;
    const uint32_t bgobjvals = w.zls.bg_vals ? w.zls.bg_vals : 0x300; // agx_pipe.c:1244
    const uint32_t load_bgobjvals = g13 ? bgobjvals | 0x400 : bgobjvals;
    const uint32_t isp_ctl = 0xc000 | (w.zls.depth_int ? kIspCtlDbiasIsInt : 0);
    const uint32_t tiling_control = cfw_->tiling_control | 1; // clustering off (render.rs:245-254)
    const uint64_t vtx_unk_f0 = 0x1c; // meta1_blocks is 0 without clustering
    // agx_pipe.c:1388-1389: tan(60 degrees) over the size
    const float merge_x = 1.732051f / static_cast<float>(p.width), merge_y = 1.732051f / static_cast<float>(p.height);
    uint32_t merge_ux, merge_uy;
    __builtin_memcpy(&merge_ux, &merge_x, 4);
    __builtin_memcpy(&merge_uy, &merge_y, 4);
    // agx_pipe.c:1366-1369: low bits of the program words
    const uint32_t bg_usc = static_cast<uint32_t>(w.bg_usc) | (p.ncolor >= 4 ? 8 : 4);
    const uint32_t eot_usc = static_cast<uint32_t>(w.eot_usc) | 4;
    const uint32_t pbg_usc = static_cast<uint32_t>(w.partial_bg_usc) | 4;
    const uint32_t ppp_ctrl = 0x202; // agx_pipe.c:1239
    const uint32_t zs_pixels = w.zls.pixels;
    const uint64_t usc_base = uva::kUscBase;
    uint64_t vs_stack = 0, fs_stack = 0;
    if ((w.scratch_vs && !stack_for(kStackVs, w.scratch_vs, vs_stack, why)) ||
        (w.scratch_fs && !stack_for(kStackFs, w.scratch_fs, fs_stack, why)))
        return false;
    // No preamble spills: helper_cfg 0 (agx_pipe.c:1415, 1420)
    const uint32_t vs_helper = w.scratch_vs ? helper_word() : 0, fs_helper = w.scratch_fs ? helper_word() : 0;

    // Buffer manager growth from the last statistics (buffer.rs:446-473)
    const uint32_t used = bm_stats_.r32(BmStats::max_pages);
    bm_stats_.u32(BmStats::reset, 1);
    const uint64_t need = div_up(uint64_t{used} * 2, kBmPagesPerBlock), want = div_up(uint64_t{used} * 3, kBmPagesPerBlock);
    const uint32_t cap = max_blocks_nomemless_;
    if ((need < cap ? need : cap) > blocks_.size() && !tvb_grow(static_cast<uint32_t>(want < cap ? want : cap), true))
        return fail(why, "TVB growth");
    if (!tvb_grow(static_cast<uint32_t>(min_blocks), true)) return fail(why, "TVB growth");

    if (!begin_submit(why)) return false;
    Sub& s = *cur_;
    s.render = true;
    Wq &vq = wq_[0], &fq = wq_[1], &cq = wq_[2];
    const uint32_t vval = next_value(vq), fval = next_value(fq);
    const uint64_t count_frag = counter_, count_vtx = counter_ + 1;

    // Scene (buffer.rs:544-712)
    const uint32_t adj = b_.num_clusters > 1 ? b_.num_clusters + 1 : 1;
    const uint64_t p1 = uint64_t{cfw_->preempt1} * adj, p2 = uint64_t{cfw_->preempt2} * adj,
                   p3 = uint64_t{cfw_->preempt3} * adj;
    Obj ubuf, hmta, tmap, prmt, axfb, scene, ts, cwrd;
    if (!sub_alloc(kUser, nullptr, b_.num_clusters > 1 ? 0x10080 : 0x80, kUserAlign, ubuf) ||
        !sub_alloc(kUser, nullptr, 0x200 + layermeta_size, kUserAlign, hmta) ||
        !sub_alloc(kUser, nullptr, tilemap_size, kUserAlign, tmap) ||
        !sub_alloc(kUser, nullptr, p1 + p2 + p3, kUserAlign, prmt) ||
        !sub_alloc(kUser, nullptr, 0x8000, kUserAlign, axfb) || !sub_alloc(kShared, &Scene::kSchema, 0, 0x80, scene) ||
        !sub_alloc(kShared, &RenderTimestamps::kSchema, 0, 0x80, ts) ||
        (g14x && !sub_alloc(kGpuH, nullptr, 4, 0x80, cwrd)))
        return abort_submit(), fail(why, "out of memory");
    // Visibility counters start at zero (agx_pipe.c:1393)
    Obj oqb;
    if (w.oq_slots && !w.oq_base && !sub_alloc(kUser, nullptr, uint64_t{w.oq_slots} * 8, 0x80, oqb))
        return abort_submit(), fail(why, "out of memory");
    const uint64_t oq_va = w.oq_base ? w.oq_base : oqb.gpu;
    const uint64_t tpc_bytes = align_up(tpc_size, uat::kPage);
    if (tpc_bytes > tpc_bytes_) {
        // Earlier renders may still use the old one (buffer.rs:585-602)
        if (tpc_va_ && !cur_->allocs.push(Alloc{tpc_va_, tpc_bytes_, kUserPriv})) return abort_submit(), fail(why, "TPC");
        uint8_t* cpu = nullptr;
        tpc_va_ = tpc_bytes_ = 0;
        if (!kalloc_raw(kUserPriv, tpc_bytes, kUserAlign, cpu, tpc_va_)) return abort_submit(), fail(why, "TPC");
        tpc_bytes_ = tpc_bytes;
    }
    const uint64_t heapmeta = hmta.gpu, layermeta = hmta.gpu + 0x200, tilemap = tmap.gpu;
    const uint64_t preempt1 = prmt.gpu, preempt2 = prmt.gpu + p1, preempt3 = prmt.gpu + p1 + p2;
    scene.u64(Scene::control_word, cwrd.gpu);
    scene.u64(Scene::control_word2, cwrd.gpu);
    scene.u64(Scene::user_buffer, ubuf.gpu);
    scene.u64(Scene::stats, bm_stats_.gpu);
    const uint64_t notifier_buf = notifier_.sub(Notifier::state).va(NotifierState::unk_buf);

    // Fragment attachments: the targets (agx_batch.c:829-856)
    struct Att {
        uint64_t va, size;
    } att[kMaxRenderTargets + 1];
    uint32_t natt = 0;
    for (uint32_t i = 0; i < p.ncolor && i < kMaxRenderTargets; ++i)
        if (p.color[i].valid() && p.color[i].mem.size) att[natt++] = {vram_va(p.color[i].mem.vram), p.color[i].mem.size};
    if (p.zs.valid() && p.zs.mem.size) att[natt++] = {vram_va(p.zs.mem.vram), p.zs.mem.size};
    auto attachments = [&](const Obj& a, bool frag) {
        if (!frag) return;
        for (uint32_t i = 0; i < natt; ++i) {
            const Obj e = a.sub(Attachments::list, i);
            e.u64(Attachment::address, att[i].va);
            e.u32(Attachment::size, static_cast<uint32_t>(div_up(att[i].size, 128)));
            e.u16(Attachment::unk_c, 0x17);
            e.u16(Attachment::unk_e, 1);
        }
        a.u32(Attachments::count, natt);
    };

    // Commands (fw/vertex.rs, fw/fragment.rs)
    Obj rv, rf, msv, msf;
    const Layout *lsv = L_->get(StartVertex::kSchema), *lfv = L_->get(FinalizeVertex::kSchema),
                 *lsf = L_->get(StartFragment::kSchema), *lff = L_->get(FinalizeFragment::kSchema),
                 *lts = L_->get(Timestamp::kSchema);
    if (!lsv || !lfv || !lsf || !lff || !lts) return abort_submit(), fail(why, "out of memory");
    const uint32_t wfi = 4, ret = 4, tsz = w.ts_base ? lts->size : 0;
    const uint32_t vms = lsv->size + 2 * tsz + wfi + lfv->size + ret, fms = lsf->size + 2 * tsz + wfi + lff->size + ret;
    if (!sub_alloc(kGpuRo, &RunVertex::kSchema, 0, 0x80, rv) || !sub_alloc(kGpuRo, &RunFragment::kSchema, 0, 0x80, rf) ||
        !sub_alloc(kPriv, nullptr, vms, 0x80, msv) || !sub_alloc(kPriv, nullptr, fms, 0x80, msf))
        return abort_submit(), fail(why, "out of memory");
    const uint32_t wfi_hdr = g14x ? kOpWaitForIdle2 : wait_for_idle_header(kIdleVertex);
    const uint32_t wfi_hdr_f = g14x ? kOpWaitForIdle2 : wait_for_idle_header(kIdleFragment);

    // Vertex microsequence: Start, wait for idle, Finalize, retire (queue/render.rs:985-1096)
    {
        const Obj sv{msv.cpu, msv.gpu, lsv};
        sv.u32(StartVertex::header, kOpStartVertex);
        sv.u64(StartVertex::tiling_params, rv.va(RunVertex::tiling_params));
        sv.u64(StartVertex::job_params1, rv.va(RunVertex::job_params1));
        sv.u64(StartVertex::registers, rv.va(RunVertex::registers));
        sv.u64(StartVertex::buffer, bm_info_.gpu);
        sv.u64(StartVertex::scene, scene.gpu);
        sv.u64(StartVertex::stats, stats_vtx_.va(GpuGlobalStatsVtx::stats));
        sv.u64(StartVertex::work_queue, vq.info.gpu);
        sv.u32(StartVertex::vm_slot, kUserSlot);
        sv.u32(StartVertex::unk_38, 1);
        sv.u32(StartVertex::event_generation, kQueueId);
        sv.u32(StartVertex::buffer_slot, 0);
        sv.u64(StartVertex::event_seq, vq.event_seq);
        sv.u64(StartVertex::unk_pointer, rv.va(RunVertex::unk_pointee));
        sv.u64(StartVertex::unk_job_buf, rv.va(RunVertex::unk_buf_0));
        attachments(sv.sub(StartVertex::attachments), false);
        sv.u64(StartVertex::counter, count_vtx);
        sv.u64(StartVertex::notifier_buf, notifier_buf);
        sv.u32(StartVertex::unk_178, v13 ? 1 : 0); // !clustering
        const uint32_t at_wfi = lsv->size + tsz, at_fin = at_wfi + wfi + tsz;
        abi::wr_le32(msv.cpu + at_wfi, wfi_hdr);
        if (tsz)
            for (uint32_t k = 0; k < 2; ++k) {
                const bool start = k == 0;
                const uint32_t at = start ? lsv->size : at_wfi + wfi;
                timestamp_op(Obj{msv.cpu + at, msv.gpu + at, lts}, start, rv.sub(RunVertex::timestamp_pointers),
                             rv.sub(RunVertex::user_timestamp_pointers), rv.va(RunVertex::command_time),
                             rv.va(RunVertex::unk_ts), vq.info.gpu);
            }
        const Obj fv{msv.cpu + at_fin, msv.gpu + at_fin, lfv};
        fv.u32(FinalizeVertex::header, kOpFinalizeVertex);
        fv.u64(FinalizeVertex::scene, scene.gpu);
        fv.u64(FinalizeVertex::buffer, bm_info_.gpu);
        fv.u64(FinalizeVertex::stats, stats_vtx_.va(GpuGlobalStatsVtx::stats));
        fv.u64(FinalizeVertex::work_queue, vq.info.gpu);
        fv.u32(FinalizeVertex::vm_slot, kUserSlot);
        fv.u64(FinalizeVertex::unk_pointer, rv.va(RunVertex::unk_pointee));
        fv.u64(FinalizeVertex::fw_stamp, fw_stamps_va_ + vq.slot * 4);
        fv.u32(FinalizeVertex::stamp_value, vval);
        fv.u32(FinalizeVertex::restart_branch_offset, static_cast<uint32_t>(-static_cast<int32_t>(at_fin)));
        fv.u32(FinalizeVertex::has_attachments, 0);
        abi::wr_le32(msv.cpu + vms - ret, kRetireStampHeader);
    }
    // Fragment microsequence (queue/render.rs:472-591)
    {
        const Obj sf{msf.cpu, msf.gpu, lsf};
        sf.u32(StartFragment::header, kOpStartFragment);
        sf.u64(StartFragment::job_params2, rf.va(RunFragment::job_params2));
        sf.u64(StartFragment::job_params1, rf.va(RunFragment::job_params1));
        sf.u64(StartFragment::registers, rf.va(RunFragment::registers));
        sf.u64(StartFragment::scene, scene.gpu);
        sf.u64(StartFragment::stats, stats_frag_.va(GpuGlobalStatsFrag::stats));
        sf.u64(StartFragment::busy_flag, rf.va(RunFragment::busy_flag));
        sf.u64(StartFragment::tvb_overflow_count, rf.va(RunFragment::tvb_overflow_count));
        sf.u64(StartFragment::unk_pointer, rf.va(RunFragment::unk_pointee));
        sf.u64(StartFragment::work_queue, fq.info.gpu);
        sf.u64(StartFragment::work_item, rf.gpu);
        sf.u32(StartFragment::vm_slot, kUserSlot);
        sf.u32(StartFragment::unk_50, 1);
        sf.u32(StartFragment::event_generation, kQueueId);
        sf.u32(StartFragment::buffer_slot, 0);
        sf.u64(StartFragment::event_seq, fq.event_seq);
        sf.u64(StartFragment::unk_758_flag, rf.va(RunFragment::unk_758_flag));
        sf.u64(StartFragment::unk_job_buf, rf.va(RunFragment::unk_buf_0));
        attachments(sf.sub(StartFragment::attachments), true);
        sf.u64(StartFragment::counter, count_frag);
        sf.u64(StartFragment::notifier_buf, notifier_buf);
        const uint32_t at_wfi = lsf->size + tsz, at_fin = at_wfi + wfi + tsz;
        abi::wr_le32(msf.cpu + at_wfi, wfi_hdr_f);
        if (tsz)
            for (uint32_t k = 0; k < 2; ++k) {
                const bool start = k == 0;
                const uint32_t at = start ? lsf->size : at_wfi + wfi;
                timestamp_op(Obj{msf.cpu + at, msf.gpu + at, lts}, start, rf.sub(RunFragment::timestamp_pointers),
                             rf.sub(RunFragment::user_timestamp_pointers), rf.va(RunFragment::command_time),
                             rf.va(RunFragment::unk_ts), fq.info.gpu);
            }
        const Obj ff{msf.cpu + at_fin, msf.gpu + at_fin, lff};
        ff.u32(FinalizeFragment::header, kOpFinalizeFragment);
        ff.u64(FinalizeFragment::fw_stamp, fw_stamps_va_ + fq.slot * 4);
        ff.u32(FinalizeFragment::stamp_value, fval);
        ff.u64(FinalizeFragment::scene, scene.gpu);
        ff.u64(FinalizeFragment::buffer, bm_info_.gpu);
        ff.u64(FinalizeFragment::unk_2c, 1);
        ff.u64(FinalizeFragment::stats, stats_frag_.va(GpuGlobalStatsFrag::stats));
        ff.u64(FinalizeFragment::unk_pointer, rf.va(RunFragment::unk_pointee));
        ff.u64(FinalizeFragment::busy_flag, rf.va(RunFragment::busy_flag));
        ff.u64(FinalizeFragment::work_queue, fq.info.gpu);
        ff.u64(FinalizeFragment::work_item, rf.gpu);
        ff.u32(FinalizeFragment::vm_slot, kUserSlot);
        ff.u64(FinalizeFragment::unk_758_flag, rf.va(RunFragment::unk_758_flag));
        ff.u32(FinalizeFragment::restart_branch_offset, static_cast<uint32_t>(-static_cast<int32_t>(at_fin)));
        ff.u32(FinalizeFragment::has_attachments, natt ? 1 : 0);
        abi::wr_le32(msf.cpu + fms - ret, kRetireStampHeader);
    }

    // RunVertex (queue/render.rs:1105-1363)
    rv.u32(RunVertex::tag, kRunVertex);
    rv.u64(RunVertex::counter, count_vtx);
    rv.u32(RunVertex::vm_slot, kUserSlot);
    rv.u64(RunVertex::notifier, notifier_.gpu);
    rv.u32(RunVertex::buffer_slot, 0);
    rv.u64(RunVertex::buffer, bm_info_.gpu);
    rv.u64(RunVertex::scene, scene.gpu);
    rv.u64(RunVertex::unk_buffer_buf, kbuf_.gpu);
    if (!g14x) {
        const Obj j = rv.sub(RunVertex::job_params1);
        j.u64(VtxJobParameters1::unk_0, 0x200);
        j.f32(VtxJobParameters1::unk_8, 1e-20f);
        j.f32(VtxJobParameters1::unk_c, 1e-20f);
        j.u64(VtxJobParameters1::tvb_tilemap, tilemap);
        j.u64(VtxJobParameters1::tpc, tpc_va_);
        j.u64(VtxJobParameters1::tvb_heapmeta, heapmeta | (1ull << 63));
        j.u64(VtxJobParameters1::iogpu_unk_54, 0x3a0012006b0003ull);
        j.u64(VtxJobParameters1::iogpu_unk_56, 1);
        j.u32(VtxJobParameters1::utile_config, utile_config);
        j.u64(VtxJobParameters1::ppp_multisamplectl, w.sample_ctl);
        j.u64(VtxJobParameters1::tvb_layermeta, layermeta);
        j.u32(VtxJobParameters1::core_mask, b_.core_masks[0], 0);
        j.u32(VtxJobParameters1::core_mask, b_.core_masks[1], 1);
        j.u64(VtxJobParameters1::preempt_buf1, preempt1);
        j.u64(VtxJobParameters1::preempt_buf2, preempt2);
        j.u64(VtxJobParameters1::unk_80, 1);
        j.u64(VtxJobParameters1::preempt_buf3, preempt3 | 0x4000000000000ull);
        j.u64(VtxJobParameters1::vdm_ctrl_stream_base, w.vdm);
        j.u32(VtxJobParameters1::tiling_control, tiling_control);
        j.u64(VtxJobParameters1::usc_exec_base_ta, usc_base);
        j.u32(VtxJobParameters1::helper_program, vs_helper);
        j.u64(VtxJobParameters1::helper_arg, vs_stack);
        j.u64(VtxJobParameters1::unk_f0, vtx_unk_f0);
        j.u64(VtxJobParameters1::unk_f8, 0x8c60);
        j.u32(VtxJobParameters1::unk_118, 0x1c);
        const Obj t = rv.sub(RunVertex::tiling_params);
        t.u32(TilingParameters::rgn_size, static_cast<uint32_t>(rgn_size));
        t.u32(TilingParameters::unk_4, 0x88);
        t.u32(TilingParameters::ppp_ctrl, ppp_ctrl);
        t.u16(TilingParameters::x_max, static_cast<uint16_t>(p.width - 1));
        t.u16(TilingParameters::y_max, static_cast<uint16_t>(p.height - 1));
        t.u32(TilingParameters::te_screen, te_screen);
        t.u32(TilingParameters::te_mtile1, te_mtile1);
        t.u32(TilingParameters::te_mtile2, te_mtile2);
        t.u32(TilingParameters::tiles_per_mtile, static_cast<uint32_t>(tpm));
        t.u32(TilingParameters::tpc_stride, static_cast<uint32_t>(tpc_stride));
        t.u32(TilingParameters::unk_24, 0x100);
        t.u32(TilingParameters::unk_28, unk_28);
    } else {
        // queue/render.rs:1187-1278, in order
        const Obj ra = rv.sub(RunVertex::registers);
        uint32_t n = 0;
        reg(ra, n, 0x10141, 0x200);
        reg(ra, n, 0x1c039, tilemap);
        reg(ra, n, 0x1c9c8, tilemap);
        reg(ra, n, 0x1c041, 0);
        reg(ra, n, 0x1c9d0, 0);
        reg(ra, n, 0x1c0a1, tpc_va_);
        reg(ra, n, 0x1c031, heapmeta | (1ull << 63));
        reg(ra, n, 0x1c9c0, heapmeta | (1ull << 63));
        reg(ra, n, 0x1c051, 0x3a0012006b0003ull);
        reg(ra, n, 0x1c061, 1);
        reg(ra, n, 0x10149, utile_config);
        reg(ra, n, 0x10139, w.sample_ctl);
        reg(ra, n, 0x10111, preempt1);
        reg(ra, n, 0x1c9b0, preempt1);
        reg(ra, n, 0x10119, preempt2);
        reg(ra, n, 0x1c9b8, preempt2);
        reg(ra, n, 0x1c958, 1);
        reg(ra, n, 0x1c950, preempt3 | 0x4000000000000ull);
        reg(ra, n, 0x1c930, 0);
        reg(ra, n, 0x1c880, w.vdm);
        reg(ra, n, 0x1c898, 0);
        reg(ra, n, 0x1c948, 0);
        reg(ra, n, 0x1c888, 0);
        reg(ra, n, 0x1c890, tiling_control);
        reg(ra, n, 0x1c918, 4);
        reg(ra, n, 0x1c079, layermeta);
        reg(ra, n, 0x1c9d8, layermeta);
        reg(ra, n, 0x1c089, 0);
        reg(ra, n, 0x1c9e0, 0);
        reg(ra, n, 0x16c41, 0);
        reg(ra, n, 0x1ca40, 0);
        reg(ra, n, 0x1c9a8, 0x1c);
        reg(ra, n, 0x1c920, 0);
        reg(ra, n, 0x10151, 0);
        reg(ra, n, 0x1c199, 0);
        reg(ra, n, 0x1c1a1, 0);
        reg(ra, n, 0x1c1a9, 0);
        reg(ra, n, 0x1c1b1, 0);
        reg(ra, n, 0x1c1b9, 0);
        reg(ra, n, 0x10061, usc_base);
        reg(ra, n, 0x11801, vs_helper);
        reg(ra, n, 0x11809, vs_stack);
        reg(ra, n, 0x11f71, 0);
        reg(ra, n, 0x1c0b1, rgn_size);
        reg(ra, n, 0x1c850, rgn_size);
        reg(ra, n, 0x10131, 0x88);
        reg(ra, n, 0x10121, ppp_ctrl);
        reg(ra, n, 0x10129, (p.width - 1) | ((p.height - 1) << 16));
        reg(ra, n, 0x101b9, te_screen);
        reg(ra, n, 0x1c069, te_mtile1);
        reg(ra, n, 0x1c071, te_mtile2);
        reg(ra, n, 0x1c081, tpm);
        reg(ra, n, 0x1c0a9, tpc_stride);
        reg(ra, n, 0x10171, 0x100);
        reg(ra, n, 0x10169, unk_28);
        reg(ra, n, 0x12099, 0x1c);
        reg(ra, n, 0x1c9e8, unk_28 & 0x4fff);
        reg_finish(ra, n);
    }
    rv.u64(RunVertex::tpc, tpc_va_);
    rv.u32(RunVertex::uses_scratch, w.scratch_vs ? 1 : 0); // render.rs:1329-1331
    rv.u64(RunVertex::tpc_size, tpc_size);
    rv.u64(RunVertex::microsequence, msv.gpu);
    rv.u32(RunVertex::microsequence_size, vms);
    rv.u32(RunVertex::fragment_stamp_slot, fq.slot);
    rv.u32(RunVertex::fragment_stamp_value, fval);
    rv.sub(RunVertex::job_params2).u64(VtxJobParameters2::preempt_buf1, preempt1);
    fill_encoder_params(rv.sub(RunVertex::encoder_params));
    fill_meta(rv.sub(RunVertex::meta), vq, vval, true);
    const Obj vts = rv.sub(RunVertex::timestamp_pointers);
    vts.u64(TimestampPointers::start_addr, ts.sub(RenderTimestamps::vtx).va(JobTimestamps::start));
    vts.u64(TimestampPointers::end_addr, ts.sub(RenderTimestamps::vtx).va(JobTimestamps::end));
    if (w.ts_base) {
        const Obj u = rv.sub(RunVertex::user_timestamp_pointers);
        u.u64(TimestampPointers::start_addr, w.ts_base), u.u64(TimestampPointers::end_addr, w.ts_base + 8);
    }
    rv.u8(RunVertex::client_sequence, kQueueId & 0xff);

    // RunFragment (queue/render.rs:601-926)
    rf.u32(RunFragment::tag, kRunFragment);
    rf.u64(RunFragment::counter, count_frag);
    rf.u32(RunFragment::vm_slot, kUserSlot);
    rf.u64(RunFragment::microsequence, msf.gpu);
    rf.u32(RunFragment::microsequence_size, fms);
    rf.u64(RunFragment::notifier, notifier_.gpu);
    rf.u64(RunFragment::buffer, bm_info_.gpu);
    rf.u64(RunFragment::scene, scene.gpu);
    rf.u64(RunFragment::unk_buffer_buf, kbuf_.gpu);
    rf.u64(RunFragment::tvb_tilemap, tilemap);
    rf.u64(RunFragment::ppp_multisamplectl, w.sample_ctl);
    rf.u32(RunFragment::samples, w.samples);
    rf.u16(RunFragment::tiles_per_mtile_y, static_cast<uint16_t>(tpm_y));
    rf.u16(RunFragment::tiles_per_mtile_x, static_cast<uint16_t>(tpm_x));
    rf.u32(RunFragment::isp_merge_upper_x, merge_ux);
    rf.u32(RunFragment::isp_merge_upper_y, merge_uy);
    rf.u64(RunFragment::tile_count, tiles);
    auto aux_fb_info = [&](const Obj& a) {
        a.u32(AuxFBInfo::isp_ctl, isp_ctl);
        a.u32(AuxFBInfo::width, p.width);
        a.u32(AuxFBInfo::height, p.height);
        a.u64(AuxFBInfo::unk3, 0x100000);
    };
    auto bg_prog = [](const Obj& b, uint32_t rsrc, uint32_t usc) {
        b.u64(BackgroundProgram::rsrc_spec, rsrc);
        b.u64(BackgroundProgram::address, usc);
    };
    const enc::Zls& z = w.zls;
    if (!g14x) {
        const Obj j = rf.sub(RunFragment::job_params1);
        j.u32(FragJobParameters1::utile_config, utile_config);
        bg_prog(j.sub(FragJobParameters1::bg), w.bg_counts, bg_usc);
        j.u64(FragJobParameters1::ppp_multisamplectl, w.sample_ctl);
        j.u64(FragJobParameters1::isp_scissor_base, w.scissors);
        j.u64(FragJobParameters1::isp_dbias_base, w.depth_bias);
        aux_fb_info(j.sub(FragJobParameters1::aux_fb_info));
        j.u64(FragJobParameters1::isp_zls_pixels, zs_pixels);
        j.u64(FragJobParameters1::isp_oclqry_base, oq_va);
        j.u64(FragJobParameters1::zls_ctrl, z.control);
        j.u64(FragJobParameters1::unk_58_g14_0, g14_unk);
        j.u64(FragJobParameters1::z_load, z.z_base);
        j.u64(FragJobParameters1::z_store, z.z_base);
        j.u64(FragJobParameters1::s_load, z.s_base);
        j.u64(FragJobParameters1::s_store, z.s_base);
        j.u64(FragJobParameters1::z_load_stride, z.z_stride);
        j.u64(FragJobParameters1::z_store_stride, z.z_stride);
        j.u64(FragJobParameters1::s_load_stride, z.s_stride);
        j.u64(FragJobParameters1::s_store_stride, z.s_stride);
        j.u64(FragJobParameters1::tvb_tilemap, tilemap);
        j.u64(FragJobParameters1::tvb_layermeta, layermeta);
        j.u64(FragJobParameters1::mtile_stride_dwords, (4 * rgn_size) << 24);
        j.u64(FragJobParameters1::tvb_heapmeta, heapmeta);
        j.u64(FragJobParameters1::tile_config, tile_config);
        j.u64(FragJobParameters1::aux_fb, axfb.gpu);
        j.u64(FragJobParameters1::usc_exec_base_isp, usc_base);
        j.u32(FragJobParameters1::helper_program, fs_helper);
        j.u64(FragJobParameters1::helper_arg, fs_stack);
        j.u64(FragJobParameters1::unk_140, 0x8c60);
        j.u64(FragJobParameters1::unk_158, 0x1c);
        const Obj j2 = rf.sub(RunFragment::job_params2);
        j2.u32(FragJobParameters2::eot_rsrc_spec, w.eot_counts);
        j2.u32(FragJobParameters2::eot_usc, eot_usc);
        j2.u32(FragJobParameters2::isp_merge_upper_x, merge_ux);
        j2.u32(FragJobParameters2::isp_merge_upper_y, merge_uy);
        j2.u16(FragJobParameters2::utiles_per_mtile_y, static_cast<uint16_t>(upm_y));
        j2.u16(FragJobParameters2::utiles_per_mtile_x, static_cast<uint16_t>(upm_x));
        j2.u32(FragJobParameters2::tile_counts, te_screen);
        j2.u32(FragJobParameters2::tib_blocks, tib_blocks);
        j2.u32(FragJobParameters2::isp_bgobjdepth, z.bg_depth);
        j2.u32(FragJobParameters2::isp_bgobjvals, load_bgobjvals);
        j2.u32(FragJobParameters2::unk_3c, 1);
    } else {
        // queue/render.rs:716-791, in order
        const Obj ra = rf.sub(RunFragment::registers);
        uint32_t n = 0;
        reg(ra, n, 0x1739, 1);
        reg(ra, n, 0x10009, utile_config);
        reg(ra, n, 0x15379, w.eot_counts);
        reg(ra, n, 0x15381, eot_usc);
        reg(ra, n, 0x15369, w.bg_counts);
        reg(ra, n, 0x15371, bg_usc);
        reg(ra, n, 0x15131, merge_ux);
        reg(ra, n, 0x15139, merge_uy);
        reg(ra, n, 0x100a1, 0);
        reg(ra, n, 0x15069, 0);
        reg(ra, n, 0x15071, 0);
        reg(ra, n, 0x16058, 0);
        reg(ra, n, 0x10019, w.sample_ctl);
        reg(ra, n, 0x100b1, upm_y | (upm_x << 16));
        reg(ra, n, 0x16030, upm_y | (upm_x << 16));
        reg(ra, n, 0x100d9, te_screen);
        reg(ra, n, 0x16098, heapmeta);
        reg(ra, n, 0x15109, w.scissors);
        reg(ra, n, 0x15101, w.depth_bias);
        reg(ra, n, 0x15021, isp_ctl);
        reg(ra, n, 0x15211, (uint64_t{p.height} << 32) | p.width);
        reg(ra, n, 0x15049, 0x100000);
        reg(ra, n, 0x10051, tib_blocks);
        reg(ra, n, 0x15321, zs_pixels);
        reg(ra, n, 0x15301, z.bg_depth);
        reg(ra, n, 0x15309, bgobjvals);
        reg(ra, n, 0x15311, oq_va);
        reg(ra, n, 0x15319, z.control);
        reg(ra, n, 0x15349, 0x4040404);
        reg(ra, n, 0x15351, 0);
        reg(ra, n, 0x15329, z.z_base);
        reg(ra, n, 0x15331, z.z_base);
        reg(ra, n, 0x15339, z.s_base);
        reg(ra, n, 0x15341, z.s_base);
        reg(ra, n, 0x15231, 0);
        reg(ra, n, 0x15221, 0);
        reg(ra, n, 0x15239, 0);
        reg(ra, n, 0x15229, 0);
        reg(ra, n, 0x15401, z.z_stride);
        reg(ra, n, 0x15421, z.z_stride);
        reg(ra, n, 0x15409, z.s_stride);
        reg(ra, n, 0x15429, z.s_stride);
        reg(ra, n, 0x153c1, 0);
        reg(ra, n, 0x15411, 0);
        reg(ra, n, 0x153c9, 0);
        reg(ra, n, 0x15431, 0);
        reg(ra, n, 0x153d1, 0);
        reg(ra, n, 0x15419, 0);
        reg(ra, n, 0x153d9, 0);
        reg(ra, n, 0x15439, 0);
        reg(ra, n, 0x16429, tilemap);
        reg(ra, n, 0x16060, layermeta);
        reg(ra, n, 0x16431, (4 * rgn_size) << 24);
        reg(ra, n, 0x10039, tile_config);
        reg(ra, n, 0x16451, 0);
        reg(ra, n, 0x11821, fs_helper);
        reg(ra, n, 0x11829, fs_stack);
        reg(ra, n, 0x11f79, 0);
        reg(ra, n, 0x15359, 0);
        reg(ra, n, 0x10069, usc_base);
        reg(ra, n, 0x16020, 0);
        reg(ra, n, 0x16461, axfb.gpu);
        reg(ra, n, 0x16090, axfb.gpu);
        reg(ra, n, 0x120a1, 0x1c);
        reg(ra, n, 0x160a8, 0);
        reg(ra, n, 0x16068, frg_tilecfg);
        reg(ra, n, 0x160b8, 0);
        reg_finish(ra, n);
    }
    {
        // fragment.rs:160-205, queue/render.rs:801-862
        const Obj j3 = rf.sub(RunFragment::job_params3);
        j3.sub(FragJobParameters3::isp_dbias_base).u64(ArrayAddr::ptr, w.depth_bias);
        j3.sub(FragJobParameters3::isp_scissor_base).u64(ArrayAddr::ptr, w.scissors);
        j3.u64(FragJobParameters3::isp_oclqry_base, oq_va);
        bg_prog(j3.sub(FragJobParameters3::unk_partial_bg), w.partial_bg_counts, pbg_usc);
        bg_prog(j3.sub(FragJobParameters3::partial_bg), w.partial_bg_counts, pbg_usc);
        j3.u64(FragJobParameters3::zls_ctrl, z.control);
        j3.u64(FragJobParameters3::unk_290, g14_unk);
        j3.u64(FragJobParameters3::z_load, z.z_base);
        j3.u64(FragJobParameters3::z_partial_stride, z.z_stride);
        j3.u64(FragJobParameters3::z_store, z.z_base);
        j3.u64(FragJobParameters3::z_partial, z.z_base);
        j3.u64(FragJobParameters3::s_load, z.s_base);
        j3.u64(FragJobParameters3::s_partial_stride, z.s_stride);
        j3.u64(FragJobParameters3::s_store, z.s_base);
        j3.u64(FragJobParameters3::s_partial, z.s_base);
        j3.u32(FragJobParameters3::tib_blocks, tib_blocks);
        aux_fb_info(j3.sub(FragJobParameters3::aux_fb_info));
        j3.u64(FragJobParameters3::tile_config, tile_config);
        const uint16_t eots[2] = {FragJobParameters3::unk_partial_eot, FragJobParameters3::partial_eot};
        for (uint16_t f : eots) {
            const Obj e = j3.sub(f);
            e.u32(EotProgram::rsrc_spec, w.eot_counts); // partial end of tile: the end-of-tile program
            e.u32(EotProgram::address, eot_usc);
        }
        j3.u32(FragJobParameters3::isp_bgobjdepth, z.bg_depth);
        j3.u32(FragJobParameters3::isp_bgobjvals, bgobjvals);
        j3.u32(FragJobParameters3::sample_size, w.sample_bytes);
        j3.u64(FragJobParameters3::isp_zls_pixels, zs_pixels);
    }
    fill_encoder_params(rf.sub(RunFragment::encoder_params));
    rf.u32(RunFragment::process_empty_tiles, w.process_empty_tiles ? 1 : 0);
    rf.u32(RunFragment::no_clear_pipeline_textures, 1);
    fill_meta(rf.sub(RunFragment::meta), fq, fval, true);
    rf.u64(RunFragment::unk_buf_10, g14x ? 0 : 1);
    const Obj fts = rf.sub(RunFragment::timestamp_pointers);
    fts.u64(TimestampPointers::start_addr, ts.sub(RenderTimestamps::frag).va(JobTimestamps::start));
    fts.u64(TimestampPointers::end_addr, ts.sub(RenderTimestamps::frag).va(JobTimestamps::end));
    if (w.ts_base) {
        const Obj u = rf.sub(RunFragment::user_timestamp_pointers);
        u.u64(TimestampPointers::start_addr, w.ts_base + 16), u.u64(TimestampPointers::end_addr, w.ts_base + 24);
    }
    rf.u8(RunFragment::client_sequence, kQueueId & 0xff);

    // Queue entries: vertex after the previous fragment and compute work, fragment after this vertex work
    uint64_t vwptr = vq.wptr, fwptr = fq.wptr, va = 0;
    const uint32_t vdone = vq.rs.r32(RingState::gpu_doneptr), fdone = fq.rs.r32(RingState::gpu_doneptr);
    bool ok = true;
    if (fq.ran && (ok = barrier(s, vq, fq, fq.value, kBarrierQueue, vval, va))) ok = ring_push(vq.ring, vwptr, vdone, va);
    if (ok && cq.ran && (ok = barrier(s, vq, cq, cq.value, kBarrierQueue, vval, va))) ok = ring_push(vq.ring, vwptr, vdone, va);
    if (ok && bm_rebind_) {
        Obj ib;
        if ((ok = sub_alloc(kPriv, &InitBuffer::kSchema, 0, 0x80, ib))) {
            ib.u32(InitBuffer::tag, kInitBuffer);
            ib.u32(InitBuffer::vm_slot, kUserSlot);
            ib.u32(InitBuffer::buffer_slot, 0);
            ib.u32(InitBuffer::block_count, static_cast<uint32_t>(blocks_.size()));
            ib.u64(InitBuffer::buffer, bm_info_.gpu);
            ib.u32(InitBuffer::stamp_value, vval);
            ok = ring_push(vq.ring, vwptr, vdone, ib.gpu);
        }
    }
    ok = ok && ring_push(vq.ring, vwptr, vdone, rv.gpu);
    ok = ok && barrier(s, fq, vq, vval, kBarrierInternal, fval, va) && ring_push(fq.ring, fwptr, fdone, va);
    ok = ok && ring_push(fq.ring, fwptr, fdone, rf.gpu);
    if (!ok) return abort_submit(), fail(why, "work queue full");

    vq.wptr = static_cast<uint32_t>(vwptr), fq.wptr = static_cast<uint32_t>(fwptr);
    bm_rebind_ = false;
    counter_ += 2;
    vq.value = vval, fq.value = fval;
    ++vq.event_seq, ++fq.event_seq;
    vq.ran = fq.ran = true;
    bm_counter_.u32(BmCounter::count, bm_counter_.r32(BmCounter::count) + 1);
    threshold_value_ += 2;
    threshold_.u64(Threshold::value, threshold_value_);
    s.slot = fq.slot, s.value = fval, s.vslot = vq.slot, s.vvalue = vval;
    if (!finish_submit(s, seq)) return declare_lost("submit"), fail(why, "submit");
    // Fragment first: it waits for the vertex work (queue/mod.rs:361-397)
    if (!kick(fq, 0) || !kick(vq, 0)) return declare_lost("kick"), fail(why, "kick");
    return true;
}

bool Firmware::submit_compute(const enc::ComputePass& cp, uint64_t& seq, const char** why) {
    if (!cp.cdm) return fail(why, "empty compute pass");
    const bool g14x = b_.ver.g == G::k14x;
    // helper_cfg 0: no preamble spills, and gallium leaves 0x40 off (agx_pipe.c:1530-1536)
    uint64_t cs_stack = 0;
    if (cp.scratch && !stack_for(kStackCs, cp.scratch, cs_stack, why)) return false;
    const uint32_t cs_helper = cp.scratch ? helper_word() : 0;
    if (!begin_submit(why)) return false;
    Sub& s = *cur_;
    Wq &vq = wq_[0], &fq = wq_[1], &cq = wq_[2];
    (void)vq;
    const uint32_t cval = next_value(cq);
    const uint64_t count = counter_;
    const uint64_t usc_base = uva::kUscBase;

    // queue/compute.rs:80-355
    const uint64_t P = cfw_->compute_preempt1;
    Obj cpmt, rc, ms, ts;
    const Layout *lsc = L_->get(StartCompute::kSchema), *lfc = L_->get(FinalizeCompute::kSchema),
                 *lts = L_->get(Timestamp::kSchema);
    if (!lsc || !lfc || !lts) return abort_submit(), fail(why, "out of memory");
    const uint32_t wfi = 4, ret = 4, tsz = cp.ts_base ? lts->size : 0, mss = lsc->size + 2 * tsz + wfi + lfc->size + ret;
    if (!sub_alloc(kUser, nullptr, P + 32, kUserAlign, cpmt) || !sub_alloc(kGpuRo, &RunCompute::kSchema, 0, 0x80, rc) ||
        !sub_alloc(kPriv, nullptr, mss, 0x80, ms) || !sub_alloc(kShared, &JobTimestamps::kSchema, 0, 0x80, ts))
        return abort_submit(), fail(why, "out of memory");
    const uint64_t notifier_buf = notifier_.sub(Notifier::state).va(NotifierState::unk_buf);
    {
        const Obj sc{ms.cpu, ms.gpu, lsc};
        sc.u32(StartCompute::header, kOpStartCompute);
        sc.u64(StartCompute::unk_pointer, rc.va(RunCompute::unk_pointee));
        sc.u64(StartCompute::job_params1, rc.va(RunCompute::job_params1));
        sc.u64(StartCompute::registers, rc.va(RunCompute::registers));
        sc.u64(StartCompute::stats, stats_comp_.gpu);
        sc.u64(StartCompute::work_queue, cq.info.gpu);
        sc.u32(StartCompute::vm_slot, kUserSlot);
        sc.u32(StartCompute::unk_28, 1);
        sc.u32(StartCompute::event_generation, kQueueId);
        sc.u64(StartCompute::event_seq, cq.event_seq);
        sc.u64(StartCompute::job_params2, rc.va(RunCompute::job_params2));
        sc.u64(StartCompute::unk_flag, rc.va(RunCompute::unk_flag));
        sc.u64(StartCompute::counter, count);
        sc.u64(StartCompute::notifier_buf, notifier_buf);
        const uint32_t at_wfi = lsc->size + tsz, at_fin = at_wfi + wfi + tsz;
        abi::wr_le32(ms.cpu + at_wfi, g14x ? kOpWaitForIdle2 : wait_for_idle_header(kIdleCompute));
        if (tsz)
            for (uint32_t k = 0; k < 2; ++k) {
                const bool start = k == 0;
                const uint32_t at = start ? lsc->size : at_wfi + wfi;
                timestamp_op(Obj{ms.cpu + at, ms.gpu + at, lts}, start, rc.sub(RunCompute::timestamp_pointers),
                             rc.sub(RunCompute::user_timestamp_pointers), rc.va(RunCompute::command_time),
                             rc.va(RunCompute::context_store_req), cq.info.gpu);
            }
        const Obj fc{ms.cpu + at_fin, ms.gpu + at_fin, lfc};
        fc.u32(FinalizeCompute::header, kOpFinalizeCompute);
        fc.u64(FinalizeCompute::stats, stats_comp_.gpu);
        fc.u64(FinalizeCompute::work_queue, cq.info.gpu);
        fc.u32(FinalizeCompute::vm_slot, kUserSlot);
        fc.u64(FinalizeCompute::job_params2, rc.va(RunCompute::job_params2));
        fc.u64(FinalizeCompute::fw_stamp, fw_stamps_va_ + cq.slot * 4);
        fc.u32(FinalizeCompute::stamp_value, cval);
        fc.u32(FinalizeCompute::restart_branch_offset, static_cast<uint32_t>(-static_cast<int32_t>(at_fin)));
        fc.u64(FinalizeCompute::unk_flag, rc.va(RunCompute::unk_flag));
        abi::wr_le32(ms.cpu + mss - ret, kRetireStampHeader);
    }
    rc.u32(RunCompute::tag, kRunCompute);
    rc.u64(RunCompute::counter, count);
    rc.u32(RunCompute::vm_slot, kUserSlot);
    rc.u64(RunCompute::notifier, notifier_.gpu);
    if (!g14x) {
        const Obj j = rc.sub(RunCompute::job_params1);
        j.u64(CompJobParameters1::preempt_buf1, cpmt.gpu);
        j.u64(CompJobParameters1::cdm_ctrl_stream_base, cp.cdm);
        j.u64(CompJobParameters1::preempt_buf2, cpmt.gpu + P);
        j.u64(CompJobParameters1::preempt_buf3, cpmt.gpu + P + 8);
        j.u64(CompJobParameters1::preempt_buf4, cpmt.gpu + P + 16);
        j.u64(CompJobParameters1::preempt_buf5, cpmt.gpu + P + 24);
        j.u64(CompJobParameters1::usc_exec_base_cp, usc_base);
        j.u32(CompJobParameters1::helper_program, cs_helper);
        j.u64(CompJobParameters1::helper_arg, cs_stack);
        j.u64(CompJobParameters1::unk_38, 0x8c60);
        j.u32(CompJobParameters1::unk_58, 1);
    } else {
        // queue/compute.rs:274-286
        const Obj ra = rc.sub(RunCompute::registers);
        uint32_t n = 0;
        reg(ra, n, 0x1a510, cpmt.gpu);
        reg(ra, n, 0x1a420, cp.cdm);
        reg(ra, n, 0x1a4d0, cpmt.gpu + P);
        reg(ra, n, 0x1a4d8, cpmt.gpu + P + 8);
        reg(ra, n, 0x1a4e0, cpmt.gpu + P + 16);
        reg(ra, n, 0x1a4e8, cpmt.gpu + P + 24);
        reg(ra, n, 0x10071, usc_base);
        reg(ra, n, 0x11841, cs_helper);
        reg(ra, n, 0x11849, cs_stack);
        reg(ra, n, 0x11f81, 0);
        reg(ra, n, 0x1a440, 0x24201);
        reg(ra, n, 0x12091, 0);
        reg_finish(ra, n);
    }
    rc.u64(RunCompute::microsequence, ms.gpu);
    rc.u32(RunCompute::microsequence_size, mss);
    const Obj j2 = rc.sub(RunCompute::job_params2);
    j2.u64(CompJobParameters2::preempt_buf1, cpmt.gpu);
    j2.u64(CompJobParameters2::cdm_ctrl_stream_end, cp_end(cp));
    j2.u32(CompJobParameters2::unk_g14x, g14x ? 0x24201 : 0);
    fill_encoder_params(rc.sub(RunCompute::encoder_params));
    fill_meta(rc.sub(RunCompute::meta), cq, cval, true);
    const Obj cts = rc.sub(RunCompute::timestamp_pointers);
    cts.u64(TimestampPointers::start_addr, ts.va(JobTimestamps::start));
    cts.u64(TimestampPointers::end_addr, ts.va(JobTimestamps::end));
    if (cp.ts_base) {
        const Obj u = rc.sub(RunCompute::user_timestamp_pointers);
        u.u64(TimestampPointers::start_addr, cp.ts_base), u.u64(TimestampPointers::end_addr, cp.ts_base + 8);
    }
    rc.u8(RunCompute::client_sequence, kQueueId & 0xff);

    // After the previous render and compute work (agx_batch.c agx_cmd_header barriers)
    uint64_t cwptr = cq.wptr, va = 0;
    const uint32_t cdone = cq.rs.r32(RingState::gpu_doneptr);
    bool ok = true;
    if (fq.ran && (ok = barrier(s, cq, fq, fq.value, kBarrierQueue, cval, va))) ok = ring_push(cq.ring, cwptr, cdone, va);
    if (ok && cq.ran && (ok = barrier(s, cq, cq, cq.value, kBarrierQueue, cval, va))) ok = ring_push(cq.ring, cwptr, cdone, va);
    ok = ok && ring_push(cq.ring, cwptr, cdone, rc.gpu);
    if (!ok) return abort_submit(), fail(why, "work queue full");
    cq.wptr = static_cast<uint32_t>(cwptr);
    counter_ += 1;
    cq.value = cval;
    ++cq.event_seq;
    cq.ran = true;
    threshold_value_ += 1;
    threshold_.u64(Threshold::value, threshold_value_);
    s.slot = s.vslot = cq.slot, s.value = s.vvalue = cval;
    if (!finish_submit(s, seq)) return declare_lost("submit"), fail(why, "submit");
    if (!kick(cq, 0)) return declare_lost("kick"), fail(why, "kick");
    return true;
}

} // namespace fb::apple_agx
