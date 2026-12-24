// Apple AGX firmware interface: memory, VMs, initdata, channels, events and faults
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/fw.h"

#include "abi/endian.h"
#include "common/mem.h"

namespace fb::apple_agx {

using namespace fw;

namespace {

constexpr uint32_t kChanEntries = 0x100;
constexpr uint64_t kGarbageBytes = 16ull << 20; // gpu.rs:142-149
constexpr uint32_t kGarbageCount = 2048;

bool fail(const char** why, const char* w) {
    if (why) *why = w;
    return false;
}

void put32(uint8_t* p, uint32_t v) { abi::wr_le32(p, v); }

// Stamp values step by 0x100; a passed b (event.rs:58-80)
bool stamp_ge(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) >= 0; }

} // namespace

// Outstanding work of a slot up to the failed value (workqueue.rs:950-975)
bool Firmware::Sub::hit(uint32_t sl, uint32_t v) const {
    return (sl == slot && stamp_ge(v, value)) || (sl == vslot && stamp_ge(v, vvalue));
}

// ---------------------------------------------------------------------------------------------------------------
// Memory

bool Firmware::kalloc_raw(HeapId h, uint64_t bytes, uint32_t align, uint8_t*& cpu, uint64_t& va) {
    return heaps_[h].alloc(bytes, align, cpu, va);
}

bool Firmware::kalloc(HeapId h, uint64_t bytes, Obj& o, const Schema* s, uint32_t align) {
    o = {};
    if (s) {
        o.l = L_->get(*s);
        if (!o.l) return false;
        bytes = o.l->size;
    }
    return kalloc_raw(h, bytes ? bytes : 4, align, o.cpu, o.gpu);
}

void Firmware::free_alloc(const Alloc& a) {
    if (!a.va) return;
    // The firmware caches these mappings: reuse only after a firmware cache flush (gpu.rs:1268-1311)
    if (cached_[a.heap] && !lost_) {
        if (garbage_.push(a)) {
            garbage_bytes_ += a.bytes;
            return;
        }
    }
    heaps_[a.heap].free(a.va, a.bytes);
}

void Firmware::collect_garbage(bool force) {
    if (garbage_.empty()) return;
    if (!force && garbage_.size() < kGarbageCount && garbage_bytes_ < kGarbageBytes) return;
    if (!lost_ && !flush_fw_cache()) return;
    for (const Alloc& a : garbage_) heaps_[a.heap].free(a.va, a.bytes);
    garbage_.clear();
    garbage_bytes_ = 0;
}

bool Firmware::map_mmio(uint64_t pa, uint64_t bytes, uat::Prot prot, uint64_t& iova) {
    if (mmio_next_ + bytes + uat::kPage > iova::kMmioTop) return false;
    iova = mmio_next_;
    if (!kpt_.map(iova, pa, bytes, prot)) return false;
    mmio_next_ += bytes + uat::kPage; // guard page (gpu.rs:633-645)
    return true;
}

// HwDataB.io_mappings[m.index] (gpu.rs:945-1005)
bool Firmware::iomap(const hw::IoMap& m, Obj iom) {
    const uint32_t dies = m.per_die ? b_.chip->dies : 1;
    const uint64_t off = m.base & uat::kPageMask, pbase = m.base - off;
    const uint64_t map_size = ((m.base + m.size + uat::kPageMask) & ~uat::kPageMask) - pbase;
    if (!((off == 0 && map_size == m.size) || (m.count == 1 && !m.per_die))) return false;
    const uint64_t total = map_size * m.count * dies;
    if (mmio_next_ + total + uat::kPage > iova::kMmioTop) return false;
    const uint64_t iova = mmio_next_;
    uint64_t at = iova;
    for (uint32_t die = 0; die < dies; ++die)
        for (uint32_t i = 0; i < m.count; ++i) {
            const uint64_t pa = pbase + die * hw::kDieStride + uint64_t{i} * m.stride;
            if (!kpt_.map(at, pa, map_size, m.rw ? uat::kFwMmioRw : uat::kFwMmioRo)) return false;
            at += map_size;
        }
    mmio_next_ += total + uat::kPage;
    iom.u64(IOMapping::phys_addr, m.base);
    iom.u64(IOMapping::virt_addr, iova + off);
    iom.u32(IOMapping::total_size, m.size * m.count * dies);
    iom.u32(IOMapping::element_size, m.size);
    iom.u64(IOMapping::readwrite, m.rw ? 1 : 0);
    return true;
}

bool Firmware::rtkit_buf(uint64_t bytes, uint64_t& iova, uint8_t*& cpu) {
    if (!ready_) return false;
    bytes = (bytes + uat::kPageMask) & ~uat::kPageMask;
    if (!bytes || rtkit_next_ + bytes + uat::kPage > iova::kRtkitTop) return false;
    auto* b = usr::make<DmaBuf>();
    if (!b) return false;
    if (!p_.dma_alloc(p_.ctx, bytes, true, *b) || !fixed_.push(b)) {
        if (b->cpu) p_.dma_free(p_.ctx, *b);
        usr::destroy(b);
        return false;
    }
    if (!kpt_.map_pages(rtkit_next_, b->pages.data(), b->pages.size(), uat::kFwSharedRw)) return false;
    iova = rtkit_next_, cpu = b->cpu;
    rtkit_next_ += bytes + uat::kPage; // guard page (gpu.rs:393-411)
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Initialization

bool Firmware::init_vms(const char** why) {
    // Handoff with the firmware's page table code: it answers once the ASC CPU runs (mmu.rs:950-985)
    if (b_.handoff.bytes < uat::handoff::kBytes || b_.ttbs.bytes < uat::kTtbsBytes || b_.pagetables.bytes < uat::kPage ||
        (b_.pagetables.pa & uat::kPageMask))
        return fail(why, "UAT reserved memory too small");
    ho_ = uat::Handoff(b_.handoff.cpu);
    if (!ho_.init(100, [&] { p_.delay_us(p_.ctx, 10000); })) return fail(why, "UAT handoff: firmware not running");

    pool_.init(p_);
    // The bootloader's firmware VM root and whatever tables it built in the region stay readable
    for (uint64_t o = 0; o + uat::kPage <= b_.pagetables.bytes; o += uat::kPage)
        if (!pool_.adopt(b_.pagetables.pa + o, b_.pagetables.cpu + o)) return fail(why, "out of memory");
    const uint32_t oas = b_.chip->uat_oas;
    if (!kpt_.init(pool_.ops(), b_.pagetables.pa, false, oas) || !klower_.init(pool_.ops(), 0, true, oas) ||
        !uvm_.init(pool_.ops(), 0, true, oas))
        return fail(why, "UAT tables");

    // Slot 0: firmware VM; slot 1: gpu-srv, with the firmware half on G14X (gpu.rs:663-668, mmu.rs:1542-1597)
    ho_.lock();
    uat::write_slot(b_.ttbs.cpu, 0, klower_.ttb() | uat::kTtbValid, b_.pagetables.pa | uat::kTtbValid);
    for (uint32_t s = 1; s < uat::kNumCtx; ++s) uat::write_slot(b_.ttbs.cpu, s, 0, 0);
    const bool g14x = b_.ver.g == G::k14x;
    uat::write_slot(b_.ttbs.cpu, kUserSlot, uat::ttb_slot_value(uvm_.ttb(), kUserSlot),
                    g14x ? uat::ttb_slot_value(b_.pagetables.pa, kUserSlot) : 0);
    ho_.unlock();
    if (p_.tlbi) p_.tlbi(p_.ctx, 0xFFFF, 0, 0);
    return true;
}

bool Firmware::init_heaps(const char** why) {
    struct H {
        HeapId id;
        uat::PageTable* pt;
        uint32_t asid;
        uint64_t base, top;
        uat::Prot prot;
        bool wc, cached;
        uint64_t arena;
    };
    // gpu.rs:426-482, file.rs:394-442
    const H hs[] = {
        {kPriv, &kpt_, 0, iova::kPriv, iova::kPrivTop, uat::kFwPrivRw, true, true, 1 << 20},
        {kGpuRo, &kpt_, 0, iova::kGpuRo, iova::kGpuRoTop, uat::kGpuRoFwPrivRw, true, true, 1 << 20},
        {kShared, &kpt_, 0, iova::kShared, iova::kSharedTop, uat::kFwSharedRw, true, false, 1 << 20},
        {kSharedRo, &kpt_, 0, iova::kSharedRo, iova::kSharedRoTop, uat::kFwSharedRo, true, false, 64 << 10},
        {kGpuH, &kpt_, 0, iova::kGpu, iova::kGpuTop, uat::kGpuFwSharedRw, true, false, 64 << 10},
        {kUser, &uvm_, kUserSlot, uva::kDrv, uva::kDrvTop, uat::kGpuSharedRw, false, false, 512 << 10},
        {kUserPriv, &uvm_, kUserSlot, uva::kDrvPriv, uva::kDrvPrivTop, uat::kGpuFwPrivRw, true, false, 64 << 10},
        {kUscPassH, &uvm_, kUserSlot, uva::kUscPass, uva::kUscPassTop, uat::kGpuSharedRw, false, false, 1 << 20},
        {kPassH, &uvm_, kUserSlot, uva::kPass, uva::kPassTop, uat::kGpuSharedRw, false, false, 1 << 20},
        {kCodeH, &uvm_, kUserSlot, uva::kCode, uva::kCodeTop, uat::kGpuSharedRw, false, false, 256 << 10},
    };
    for (const H& h : hs) {
        if (!heaps_[h.id].init(p_, *h.pt, h.asid, h.base, h.top, h.prot, h.wc, h.arena)) return fail(why, "heap");
        cached_[h.id] = h.cached;
    }
    mmio_next_ = iova::kMmio;
    rtkit_next_ = iova::kRtkit;
    return true;
}

bool Firmware::tx_init(TxChan& c, uint32_t entries, uint32_t bytes, bool ring_shared, bool fwctl) {
    c.entries = entries, c.bytes = bytes, c.wptr = 0, c.fwctl = fwctl;
    return kalloc(kShared, 0, c.state, fwctl ? &FwCtlChannelState::kSchema : &ChannelState::kSchema) &&
           kalloc_raw(ring_shared ? kShared : kPriv, uint64_t{entries} * bytes, 0x100, c.ring, c.ring_va);
}

bool Firmware::rx_init(RxChan& c, uint32_t subs, uint32_t entries, uint32_t bytes) {
    c.entries = entries, c.bytes = bytes, c.rptr = 0;
    const Layout* l = L_->get(ChannelState::kSchema);
    if (!l) return false;
    c.state.l = l;
    return kalloc_raw(kShared, uint64_t{l->size} * subs, 0x100, c.state.cpu, c.state.gpu) &&
           kalloc_raw(kShared, uint64_t{subs} * entries * bytes, 0x100, c.ring, c.ring_va);
}

bool Firmware::init_channels(const char** why) {
    const Layout* pipe = L_->get(RunWorkQueueMsg::kSchema);
    const Layout* dc = L_->get(DeviceControlMsg::kSchema);
    const Layout* ctl = L_->get(FwCtlMsg::kSchema);
    const Layout* ev = L_->get(EventMsg::kSchema);
    const Layout* log = L_->get(FwLogMsg::kSchema);
    const Layout* logp = L_->get(FwLogPayloadMsg::kSchema);
    const Layout* kt = L_->get(KTraceMsg::kSchema);
    const Layout* stm = L_->get(StatsMsg::kSchema);
    if (!pipe || !dc || !ctl || !ev || !log || !logp || !kt || !stm) return fail(why, "out of memory");
    // Order and heaps of gpu.rs:689-779 and channel.rs
    for (auto& prio : pipes_)
        for (TxChan& c : prio)
            if (!tx_init(c, kChanEntries, pipe->size, false, false)) return fail(why, "pipe channels");
    if (!tx_init(fwctl_, kChanEntries, ctl->size, true, true)) return fail(why, "fwctl channel");
    uint64_t payload_va = 0;
    if (!rx_init(event_, 1, kChanEntries, ev->size) || !rx_init(fwlog_, 6, kChanEntries, log->size) ||
        !kalloc_raw(kShared, uint64_t{6} * kChanEntries * logp->size, 0x100, fwlog_payload_, payload_va) ||
        !rx_init(ktrace_, 1, 0x200, kt->size) || !rx_init(stats_, 1, kChanEntries, stm->size))
        return fail(why, "event channels");
    fwlog_payload_va_ = payload_va;
    if (!tx_init(devctrl_, kChanEntries, dc->size, false, false)) return fail(why, "device control channel");
    return true;
}

bool Firmware::init_data(const char** why) {
    const Layout* gl = L_->get(Globals::kSchema);
    const Layout* hb = L_->get(HwDataB::kSchema);
    if (!gl || !hb) return fail(why, "out of memory");
    // m1n1 computes these as drm/asahi does (initdata.rs:489-518, 668-697, 822-849): sizes must match the version
    if (b_.globals.bytes != gl->size) return fail(why, "globals blob does not match the firmware version");
    if (b_.hwdata_b.bytes < hb->size || !b_.hwdata_a.bytes) return fail(why, "hw-cal blobs missing");
    uint8_t* cpu = nullptr;
    uint64_t va = 0;
    if (!kalloc_raw(kPriv, b_.hwdata_a.bytes, 0x100, cpu, va)) return fail(why, "out of memory");
    __builtin_memcpy(cpu, b_.hwdata_a.cpu, b_.hwdata_a.bytes);
    hwdata_a_ = {cpu, va, nullptr};
    if (!kalloc_raw(kPriv, b_.hwdata_b.bytes, 0x100, cpu, va)) return fail(why, "out of memory");
    __builtin_memcpy(cpu, b_.hwdata_b.cpu, b_.hwdata_b.bytes);
    hwdata_b_ = {cpu, va, hb};
    if (!kalloc_raw(kPriv, gl->size, 0x100, cpu, va)) return fail(why, "out of memory");
    __builtin_memcpy(cpu, b_.globals.cpu, gl->size);
    globals_ = {cpu, va, gl};

    // Kernel-dependent values of the blob (mmu.rs:143, gpu.rs:130, mmu.rs:1535)
    if (hwdata_b_.r64(HwDataB::unk_30) != iova::kUnkPage ||
        hwdata_b_.r64(HwDataB::timestamp_area_base) != iova::kTimestamp)
        return fail(why, "hw-cal-b blob does not match the firmware VM layout");

    // MMIO windows of the firmware
    uint16_t field = HwDataB::io_mappings;
    if (!hwdata_b_.has(field)) field = hwdata_b_.has(HwDataB::io_mappings13_3) ? HwDataB::io_mappings13_3
                                       : hwdata_b_.has(HwDataB::io_mappings13) ? HwDataB::io_mappings13
                                                                                : HwDataB::io_mappings12;
    const uint32_t nmaps = hwdata_b_.field_count(field);
    for (uint32_t i = 0; i < cfw_->niomaps; ++i) {
        const hw::IoMap& m = cfw_->iomaps[i];
        if (m.index >= nmaps || !iomap(m, hwdata_b_.sub(field, m.index))) return fail(why, "MMIO window");
    }
    // Fields behind io_mappings: sgx_sram_ptr from 13.0b4, then chip_id (fw/initdata.rs:666-671)
    const uint32_t sram_at = hb->size, chip_at = hb->size + (b_.ver.v >= V::k13_0b4 ? 8 : 0);
    if (b_.hwdata_b.bytes < chip_at + 4 || abi::rd_le32(hwdata_b_.cpu + chip_at) != b_.chip->chip_id)
        return fail(why, "hw-cal-b blob does not match the chip and firmware version");
    // m1n1 fills it from the ADT's gpu-region-base, the TTB region drm/asahi takes too (kboot_gpu.c:693,
    // initdata.rs:569, mmu.rs:1535)
    const uint32_t ttb_at = chip_at + hwdatab_ttb_from_chip(b_.ver.v);
    if (b_.hwdata_b.bytes < ttb_at + 8 || abi::rd_le64(hwdata_b_.cpu + ttb_at) != b_.ttbs.pa)
        return fail(why, "hw-cal-b blob does not match the TTB region");
    // G14X: SRAM window (gpu.rs:579-601)
    if (cfw_->sram_size && b_.ver.v >= V::k13_0b4) {
        uint64_t sram = 0;
        if (!map_mmio(cfw_->sram_base, cfw_->sram_size, uat::kFwSharedRw, sram)) return fail(why, "SRAM window");
        abi::wr_le64(hwdata_b_.cpu + sram_at, sram);
    }

    // Buffer manager control, at the same place for the GPU (lower half) and the firmware (gpu.rs:487-500)
    auto* bm = usr::make<DmaBuf>();
    if (!bm || !p_.dma_alloc(p_.ctx, uat::kPage, true, *bm) || !fixed_.push(bm)) {
        if (bm && bm->cpu) p_.dma_free(p_.ctx, *bm);
        usr::destroy(bm);
        return fail(why, "out of memory");
    }
    if (!klower_.map(iova::kBufMgrLow, bm->pages[0], uat::kPage, uat::kGpuSharedRw) ||
        !kpt_.map(iova::kBufMgrHigh, bm->pages[0], uat::kPage, uat::kFwSharedRw))
        return fail(why, "buffer manager control");

    // Zeroed page at the address HwDataB.unk_30 names, in the gpu-srv VM (file.rs:437-442)
    auto* dummy = usr::make<DmaBuf>();
    if (!dummy || !p_.dma_alloc(p_.ctx, uat::kPage, false, *dummy) || !fixed_.push(dummy)) {
        if (dummy && dummy->cpu) p_.dma_free(p_.ctx, *dummy);
        usr::destroy(dummy);
        return fail(why, "out of memory");
    }
    if (!uvm_.map(iova::kUnkPage, dummy->pages[0], uat::kPage, uat::kGpuSharedRw)) return fail(why, "dummy page");

    // Stamps (event.rs:150-165)
    if (!kalloc_raw(kShared, kNumEvents * 4, 0x100, stamps_, stamps_va_)) return fail(why, "out of memory");
    for (uint32_t s = 0; s < kNumEvents; ++s) put32(stamps_ + s * 4, s << 24);
    if (!kalloc_raw(kPriv, kNumEvents * 4, 0x100, cpu, fw_stamps_va_)) return fail(why, "out of memory");

    // Statistics (initdata.rs:870-892)
    if (!kalloc(kPriv, 0, stats_vtx_, &GpuGlobalStatsVtx::kSchema) ||
        !kalloc(kPriv, 0, stats_frag_, &GpuGlobalStatsFrag::kSchema) ||
        !kalloc(kPriv, 0, stats_comp_, &GpuStatsComp::kSchema))
        return fail(why, "out of memory");
    const Obj fs = stats_frag_.sub(GpuGlobalStatsFrag::stats);
    fs.u32(GpuStatsFrag::cur_stamp_id, 0xFFFFFFFFu);
    fs.u32(GpuStatsFrag::unk_id, 0xFFFFFFFFu);

    // FwStatus (initdata.rs:957-961)
    if (!kalloc(kShared, 0, fwstatus_, &FwStatus::kSchema)) return fail(why, "out of memory");
    const Obj fc = fwstatus_.sub(FwStatus::fwctl_channel);
    fc.u64(ChannelRing::state, fwctl_.state.gpu);
    fc.u64(ChannelRing::ring, fwctl_.ring_va);

    // RuntimePointers (initdata.rs:858-953, gpu.rs:517-571)
    if (!kalloc(kPriv, 0, rtptrs_, &RuntimePointers::kSchema)) return fail(why, "out of memory");
    for (uint32_t pr = 0; pr < 4; ++pr) {
        const Obj pc = rtptrs_.sub(RuntimePointers::pipes, pr);
        const uint16_t f[3] = {PipeChannels::vtx, PipeChannels::frag, PipeChannels::comp};
        for (uint32_t t = 0; t < 3; ++t) {
            const Obj cr = pc.sub(f[t]);
            cr.u64(ChannelRing::state, pipes_[pr][t].state.gpu);
            cr.u64(ChannelRing::ring, pipes_[pr][t].ring_va);
        }
    }
    auto ring = [&](uint16_t f, uint64_t state, uint64_t ring_va) {
        const Obj cr = rtptrs_.sub(f);
        cr.u64(ChannelRing::state, state);
        cr.u64(ChannelRing::ring, ring_va);
    };
    ring(RuntimePointers::device_control, devctrl_.state.gpu, devctrl_.ring_va);
    ring(RuntimePointers::event, event_.state.gpu, event_.ring_va);
    ring(RuntimePointers::fw_log, fwlog_.state.gpu, fwlog_.ring_va);
    ring(RuntimePointers::ktrace, ktrace_.state.gpu, ktrace_.ring_va);
    ring(RuntimePointers::stats, stats_.state.gpu, stats_.ring_va);
    rtptrs_.u64(RuntimePointers::stats_vtx, stats_vtx_.gpu);
    rtptrs_.u64(RuntimePointers::stats_frag, stats_frag_.gpu);
    rtptrs_.u64(RuntimePointers::stats_comp, stats_comp_.gpu);
    rtptrs_.u64(RuntimePointers::hwdata_a, hwdata_a_.gpu);
    rtptrs_.u64(RuntimePointers::hwdata_b, hwdata_b_.gpu);
    rtptrs_.u64(RuntimePointers::hwdata_b_2, hwdata_b_.gpu);
    rtptrs_.u64(RuntimePointers::fwlog_buf, fwlog_payload_va_);
    struct U {
        uint16_t f;
        uint32_t bytes;
    };
    const U unk[] = {{RuntimePointers::unkptr_190, 0x80}, {RuntimePointers::unkptr_198, 0xc0},
                     {RuntimePointers::unkptr_1b8, 0x1000}, {RuntimePointers::unkptr_1c0, 0x300},
                     {RuntimePointers::unkptr_1c8, 0x1000}};
    for (const U& u : unk) {
        if (!rtptrs_.has(u.f)) continue;
        if (!kalloc_raw(kPriv, u.bytes, 0x100, cpu, va)) return fail(why, "out of memory");
        rtptrs_.u64(u.f, va);
    }
    rtptrs_.u64(RuntimePointers::buffer_mgr_ctl_gpu_addr, iova::kBufMgrLow);
    rtptrs_.u64(RuntimePointers::buffer_mgr_ctl_fw_addr, iova::kBufMgrHigh);
    rtptrs_.sub(RuntimePointers::gpu_scratch).u32(RuntimeScratch::unk_6b38, 0xff);

    // InitData (initdata.rs:984-1028)
    if (!kalloc(kPriv, 0, initdata_, &InitData::kSchema) || !kalloc_raw(kSharedRo, 0x4000, 0x100, cpu, va))
        return fail(why, "out of memory");
    const bool g14x = b_.ver.g == G::k14x;
    const uint16_t vi[2][4] = {{0x6ba0, 0x1f28, 0x601, 0xb0}, {0xb390, 0x70f8, 0x601, 0xb0}};
    for (uint32_t i = 0; i < 4 && b_.ver.v == V::k13_5; ++i) initdata_.u16(InitData::ver_info, vi[g14x][i], i);
    initdata_.u64(InitData::unk_buf, va);
    initdata_.u64(InitData::runtime_pointers, rtptrs_.gpu);
    initdata_.u64(InitData::globals, globals_.gpu);
    initdata_.u64(InitData::fw_status, fwstatus_.gpu);
    initdata_.u16(InitData::uat_page_size, 0x4000);
    initdata_.u8(InitData::uat_page_bits, 14);
    initdata_.u8(InitData::uat_num_levels, 3);
    const uint32_t shift[3] = {36, 25, 14}, entries[3] = {8, 2048, 2048};
    for (uint32_t i = 0; i < 3; ++i) {
        const Obj li = initdata_.sub(InitData::uat_level_info, i);
        li.u8(UatLevelInfo::unk_3, 8);
        li.u8(UatLevelInfo::unk_1, 14);
        li.u8(UatLevelInfo::unk_2, 14);
        li.u8(UatLevelInfo::index_shift, static_cast<uint8_t>(shift[i]));
        li.u16(UatLevelInfo::num_entries, static_cast<uint16_t>(entries[i]));
        li.u16(UatLevelInfo::unk_4, 0x4000);
        li.u64(UatLevelInfo::unk_8, 1);
        li.u64(UatLevelInfo::unk_10, ((1ull << b_.chip->uat_oas) - 1) & ~uat::kPageMask);
        li.u64(UatLevelInfo::index_mask, uint64_t{entries[i] - 1} << shift[i]);
    }
    initdata_.u32(InitData::host_mapped_fw_allocations, 1);
    return true;
}

bool Firmware::init(const Platform& p, const Link& l, const BootInfo& b, const char** why) {
    release();
    p_ = p, link_ = l, b_ = b;
    if (!b_.chip || !p_.dma_alloc || !p_.dma_free || !p_.delay_us || !link_.send) return fail(why, "missing hooks");
    cfw_ = hw::chip_fw(b_.chip->chip_id);
    if (!cfw_) return fail(why, "chip without firmware configuration");
    void* lm = usr::malloc(sizeof(Layouts));
    L_ = lm ? new (lm) Layouts(b_.ver) : nullptr;
    if (!L_) return fail(why, "out of memory");
    if (!init_vms(why) || !init_heaps(why) || !init_channels(why) || !init_data(why)) return false;
    ready_ = true; // RTKit buffers from here on
    if (!init_queue(why)) return false;
    if (!sys_va_.init(uva::kSys, uva::kSysTop - uva::kSys)) return fail(why, "out of memory");
    vram_phase_ = b_.vram_pa & uat::kPageMask;
    const uint64_t vbytes = (vram_phase_ + b_.vram_bytes + uat::kPageMask) & ~uat::kPageMask;
    if (b_.vram_bytes) {
        if (vbytes > uva::kVramTop - uva::kVram ||
            !uvm_.map(uva::kVram, b_.vram_pa - vram_phase_, vbytes, uat::kGpuSharedRw))
            return fail(why, "video memory mapping");
    }
    sys_off0_ = (b_.vram_bytes + uat::kPageMask) & ~uat::kPageMask;
    return true;
}

bool Firmware::start(const char** why) {
    if (!ready_) return fail(why, "not initialized");
    // Initialize sits in the ring before the firmware starts (gpu.rs:1233-1253)
    const Layout* dc = L_->get(DeviceControlMsg::kSchema);
    gpu::Vec<uint8_t> m;
    uint32_t token = 0;
    if (!dc || !m.resize(dc->size)) return fail(why, "out of memory");
    put32(m.data(), dc_tag_initialize(b_.ver));
    if (!tx_put(devctrl_, m.data(), dc->size, token)) return fail(why, "device control ring");
    if (!link_.send(link_.ctx, kEpFirmware, kMsgInit | (initdata_.gpu & kMsgAddrMask)) ||
        !link_.send(link_.ctx, kEpDoorbell, kMsgTxDoorbell | kDoorbellDevCtrl) ||
        !link_.send(link_.ctx, kEpDoorbell, kMsgTxDoorbell | kDoorbellKickFw))
        return fail(why, "mailbox");
    started_ = true;
    // The firmware takes Initialize from the ring once it runs: the first sign of life
    if (!tx_wait(devctrl_, token, 1000)) {
        declare_lost("firmware did not take the Initialize message");
        return fail(why, "firmware did not start");
    }
    return true;
}

void Firmware::release() {
    // The firmware forgets the context before its memory goes (gpu.rs:1172-1230)
    if (started_ && !lost_ && ctxdata_.cpu) {
        Obj m;
        gpu::Vec<uint8_t> buf;
        const Layout* dl = L_->get(DeviceControlMsg::kSchema);
        m.l = L_->get(DcDestroyContext::kSchema);
        if (dl && m.l && buf.resize(dl->size)) {
            m.cpu = buf.data();
            m.u32(DcDestroyContext::tag, dc_tag_destroy_context(b_.ver));
            m.u8(DcDestroyContext::ctx_23, ctxdata_.cpu[ctxdata_.off(GpuContextData::unk_23)]);
            m.u8(DcDestroyContext::ctx_0, ctxdata_.cpu[ctxdata_.off(GpuContextData::unk_0)]);
            m.u8(DcDestroyContext::ctx_1, ctxdata_.cpu[ctxdata_.off(GpuContextData::unk_1)]);
            m.u8(DcDestroyContext::ctx_4, ctxdata_.cpu[ctxdata_.off(GpuContextData::unk_4)]);
            m.u64(DcDestroyContext::gpu_context, ctxdata_.gpu);
            (void)devctrl(buf.data(), dl->size, true);
        }
    }
    for (Sub* s : subs_) {
        s->allocs.reset();
        usr::destroy(s);
    }
    subs_.reset();
    pending_allocs_.reset();
    garbage_.reset();
    for (SysMap& m : sys_)
        if (m.buf) {
            p_.dma_free(p_.ctx, *m.buf);
            usr::destroy(m.buf);
        }
    sys_.reset();
    sys_va_.reset();
    blocks_.reset();
    for (Stack& k : stacks_) k = {};
    helper_va_ = 0;
    cluster_masks_.reset();
    for (Heap& h : heaps_) h.release();
    for (DmaBuf* b : fixed_) {
        p_.dma_free(p_.ctx, *b);
        usr::destroy(b);
    }
    fixed_.reset();
    uvm_.release();
    klower_.release();
    kpt_.release();
    pool_.release();
    if (L_) usr::destroy(L_);
    L_ = nullptr;
    ctxdata_ = {};
    ready_ = started_ = lost_ = false;
}

// ---------------------------------------------------------------------------------------------------------------
// Channels

bool Firmware::tx_put(TxChan& c, const uint8_t* msg, uint32_t bytes, uint32_t& token) {
    const uint32_t next = (c.wptr + 1) % c.entries;
    // Full ring: the firmware frees entries as it takes them (channel.rs:151-173)
    for (uint32_t t = 0; c.state.r32(0) == next; ++t) {
        if (t >= 1000 || lost_) return false;
        p_.delay_us(p_.ctx, 1000);
    }
    uint8_t* e = c.ring + uint64_t{c.wptr} * c.bytes;
    __builtin_memset(e, 0, c.bytes);
    __builtin_memcpy(e, msg, bytes < c.bytes ? bytes : c.bytes);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    c.state.u32(c.fwctl ? uint16_t{FwCtlChannelState::write_ptr} : uint16_t{ChannelState::write_ptr}, next);
    c.wptr = next;
    token = next;
    return true;
}

bool Firmware::tx_wait(TxChan& c, uint32_t token, uint32_t timeout_ms) {
    for (uint32_t t = 0; t <= timeout_ms * 10; ++t) {
        if (c.state.r32(0) == token) return true; // read_ptr is the first field of both layouts
        if (link_.crashed && link_.crashed(link_.ctx)) return false;
        p_.delay_us(p_.ctx, 100);
    }
    return false;
}

bool Firmware::doorbell(uint32_t channel) {
    return !lost_ && link_.send(link_.ctx, kEpDoorbell, kMsgTxDoorbell | channel);
}

bool Firmware::devctrl(const uint8_t* msg, uint32_t bytes, bool wait) {
    uint32_t token = 0;
    if (lost_ || !tx_put(devctrl_, msg, bytes, token) || !doorbell(kDoorbellDevCtrl)) return false;
    if (wait && !tx_wait(devctrl_, token, 1000)) {
        declare_lost("device control timeout");
        return false;
    }
    return true;
}

// DestroyContext without a context flushes the firmware's data cache (gpu.rs:1362-1403)
bool Firmware::flush_fw_cache() {
    Obj m;
    gpu::Vec<uint8_t> buf;
    const Layout* dl = L_->get(DeviceControlMsg::kSchema);
    m.l = L_->get(DcDestroyContext::kSchema);
    if (!dl || !m.l || !buf.resize(dl->size)) return false;
    m.cpu = buf.data();
    m.u32(DcDestroyContext::tag, dc_tag_destroy_context(b_.ver));
    m.u8(DcDestroyContext::ctx_0, 0xff);
    m.u8(DcDestroyContext::ctx_1, 0xff);
    return devctrl(buf.data(), dl->size, true);
}

// ---------------------------------------------------------------------------------------------------------------
// Events, faults and completion

uint32_t Firmware::stamp(uint32_t slot) const {
    return __atomic_load_n(reinterpret_cast<const uint32_t*>(stamps_ + slot * 4), __ATOMIC_ACQUIRE);
}

void Firmware::declare_lost(const char* why) {
    (void)why;
    lost_ = true;
    for (Sub* s : subs_) s->failed = true;
}

void Firmware::mark_pending_stamps() {
    const bool v135 = b_.ver.v >= V::k13_5;
    for (uint32_t i = 0; i < globals_.field_count(Globals::pending_stamps); ++i) {
        const Obj ps = globals_.sub(Globals::pending_stamps, i);
        const uint32_t info = ps.r32(PendingStamp::info);
        if (!(info & 1)) continue;
        const uint32_t slot = v135 ? (info >> 4) & 0x7f : (info >> 3) & 0x7f;
        const uint32_t value = ps.r32(PendingStamp::wait_value);
        for (Sub* s : subs_)
            if (s->hit(slot, value)) s->failed = true;
        ps.u32(PendingStamp::info, 0);
        ps.u32(PendingStamp::wait_value, 0);
    }
}

// The firmware halts on a fault and resumes when told (gpu.rs:1070-1102)
void Firmware::recover() {
    const Obj fl = fwstatus_.sub(FwStatus::flags);
    uint32_t halted = fl.r32(FwStatusFlags::halted);
    for (uint32_t t = 0; !halted && t < 1000; ++t) {
        p_.delay_us(p_.ctx, 100);
        halted = fl.r32(FwStatusFlags::halted);
    }
    if (!halted) return;
    fl.u32(FwStatusFlags::halted, 0);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    fl.u32(FwStatusFlags::resume, 1);
}

void Firmware::handle_fault(bool timeout, int32_t slot) {
    (void)slot;
    if (timeout) ++st_.timeouts;
    else ++st_.faults;
    // regs.rs:356-475: valid bit 0, address bits 63:30 (G14X: its own register), in units of 64 bytes
    if (link_.sgx_read64) {
        const bool g14x = b_.ver.g == G::k14x;
        const uint64_t info = link_.sgx_read64(link_.ctx, g14x ? kFaultInfoG14x : kFaultInfo);
        if (info & 1) {
            st_.last_fault_info = static_cast<uint32_t>(info);
            st_.last_fault_addr = g14x ? link_.sgx_read64(link_.ctx, kFaultAddrG14x) << 6 : (info >> 30) << 6;
        }
    }
    mark_pending_stamps();
    recover();
}

void Firmware::handle_event(const uint8_t* m) {
    const uint32_t tag = abi::rd_le32(m);
    auto w = [&](uint32_t i) { return abi::rd_le32(m + 4 + i * 4); };
    switch (tag) {
    case kEvFlag: break; // completion: the stamps are read directly
    case kEvFault: handle_fault(false, -1); break;
    case kEvTimeout: handle_fault(true, static_cast<int32_t>(w(2))); break;
    case kEvGrowTvb: {
        // channel.rs:394-409, gpu.rs:1531-1562
        ++st_.grows;
        (void)tvb_grow(static_cast<uint32_t>(blocks_.size()) + 10, false);
        const Layout* dl = L_->get(DeviceControlMsg::kSchema);
        Obj a;
        gpu::Vec<uint8_t> buf;
        a.l = L_->get(DcGrowTvbAck::kSchema);
        if (!dl || !a.l || !buf.resize(dl->size)) break;
        a.cpu = buf.data();
        a.u32(DcGrowTvbAck::tag, dc_tag_grow_tvb_ack(b_.ver));
        a.u32(DcGrowTvbAck::unk_4, 1);
        a.u32(DcGrowTvbAck::buffer_slot, w(1));
        a.u32(DcGrowTvbAck::vm_slot, w(0));
        a.u32(DcGrowTvbAck::counter, w(2));
        a.u64(DcGrowTvbAck::halt_count, fwstatus_.sub(FwStatus::flags).r64(FwStatusFlags::halt_count));
        (void)devctrl(buf.data(), dl->size, false);
        break;
    }
    case kEvChannelError: {
        // gpu.rs:1446-1529
        ++st_.channel_errors;
        const uint32_t pipe = w(1), slot = w(2), value = w(3);
        for (Sub* s : subs_)
            if (s->hit(slot, value)) s->failed = true;
        const Layout* dl = L_->get(DeviceControlMsg::kSchema);
        Obj r;
        gpu::Vec<uint8_t> buf;
        r.l = L_->get(DcRecoverChannel::kSchema);
        if (!dl || !r.l || !buf.resize(dl->size)) break;
        r.cpu = buf.data();
        uint64_t info = 0;
        for (const Wq& q : wq_)
            if (q.slot == slot) info = q.info.gpu;
        r.u32(DcRecoverChannel::tag, dc_tag_recover_channel(b_.ver));
        r.u32(DcRecoverChannel::pipe_type, pipe);
        r.u64(DcRecoverChannel::work_queue, info);
        r.u32(DcRecoverChannel::event_value, value);
        (void)devctrl(buf.data(), dl->size, true);
        break;
    }
    default: break;
    }
}

void Firmware::drain_events() {
    for (uint32_t n = 0; n < event_.entries; ++n) {
        const uint32_t w = event_.state.r32(ChannelState::write_ptr);
        if (w == event_.rptr || w >= event_.entries) return;
        handle_event(event_.ring + uint64_t{event_.rptr} * event_.bytes);
        event_.rptr = (event_.rptr + 1) % event_.entries;
        event_.state.u32(ChannelState::read_ptr, event_.rptr);
    }
}

// Firmware log, trace and statistics rings only need draining (channel.rs:457-600)
void Firmware::drain_logs() {
    auto drain = [&](RxChan& c, uint32_t sub, uint32_t& rptr) {
        const Obj st{c.state.cpu + sub * c.state.l->size, c.state.gpu + sub * c.state.l->size, c.state.l};
        for (uint32_t n = 0; n < c.entries; ++n) {
            const uint32_t w = st.r32(ChannelState::write_ptr);
            if (w == rptr || w >= c.entries) return;
            if (&c == &fwlog_) ++st_.fw_log;
            rptr = (rptr + 1) % c.entries;
            st.u32(ChannelState::read_ptr, rptr);
        }
    };
    for (uint32_t s = 0; s < 6; ++s) drain(fwlog_, s, fwlog_rptr_[s]);
    drain(ktrace_, 0, ktrace_.rptr);
    drain(stats_, 0, stats_.rptr);
}

void Firmware::poll() {
    if (!ready_) return;
    if (link_.crashed && link_.crashed(link_.ctx) && !lost_) declare_lost("RTKit crash");
    uint8_t ep = 0;
    uint64_t msg = 0;
    // RX doorbells only say that rings have news (gpu.rs:363-378)
    if (link_.recv)
        for (uint32_t n = 0; n < 64 && link_.recv(link_.ctx, ep, msg); ++n) {}
    if (started_) {
        drain_logs();
        drain_events();
    }
    retire();
}

bool Firmware::service() {
    poll();
    return subs_.empty();
}

void Firmware::retire() {
    size_t n = 0;
    while (n < subs_.size()) {
        Sub* s = subs_[n];
        if (!s->failed && !stamp_ge(stamp(s->slot), s->value)) break;
        ++n;
    }
    if (!n) return;
    const Obj ps = globals_;
    for (size_t i = 0; i < n; ++i) {
        Sub* s = subs_[i];
        for (const Alloc& a : s->allocs) free_alloc(a);
        if (s->failed) ++st_.failed;
        if (s->seq > done_) done_ = s->seq;
        // Matches the increment at submit (gpu.rs:1142-1155, 1621-1628)
        const uint32_t pend = ps.r32(Globals::pending_submissions);
        if (pend) ps.u32(Globals::pending_submissions, pend - 1);
        s->allocs.reset();
        usr::destroy(s);
    }
    for (size_t i = n; i < subs_.size(); ++i) subs_[i - n] = subs_[i];
    for (size_t i = 0; i < n; ++i) subs_.pop();
    collect_garbage(false);
}

bool Firmware::passed(uint64_t seq) {
    if (seq <= done_) return true;
    poll();
    return seq <= done_ || lost_;
}

bool Firmware::wait(uint64_t seq, uint32_t timeout_ms) {
    const uint64_t start = p_.now_us ? p_.now_us(p_.ctx) : 0;
    for (uint64_t spins = 0;; ++spins) {
        if (passed(seq)) return !lost_;
        const uint64_t now = p_.now_us ? p_.now_us(p_.ctx) : spins * 50;
        if (now - start > uint64_t{timeout_ms} * 1000) {
            declare_lost("command timeout");
            retire();
            return false;
        }
        p_.delay_us(p_.ctx, 50);
    }
}

} // namespace fb::apple_agx
