// Vivante GC device: reset, identification, MMU, front end ring and events
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/vivante-gc/device.h"
#include "drivers/fb_drv.h"
#include "common/klog.h"
#include "common/ring_client.h"

namespace fb::viv {

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32, k2G = uint64_t{1} << 31, k128M = uint64_t{1} << 27;
constexpr uint64_t kHangUs = 5000000; // no FE progress while work is queued
constexpr uint32_t kSafeFill = 0xdead55aau; // Linux etnaviv_mmu.c, the bad page

template <class Pred> bool poll(const Device& d, uint64_t us, Pred done) {
    const uint64_t end = d.now_us() + us;
    while (!done())
        if (d.now_us() > end) return done();
    return true;
}

void delay_us(const Device& d, uint32_t us) {
    const uint64_t end = d.now_us() + us;
    while (d.now_us() <= end) {}
}

void load_clock(Device& d, uint32_t clock) {
    d.wr(hi::kClockControl, clock | hi::kFscaleCmdLoad);
    d.wr(hi::kClockControl, clock);
}

bool table_page(void* ctx, TablePage& out) {
    Device& d = *static_cast<Device*>(ctx);
    Dma m;
    if (!dma_alloc(*d.ring, kPage, k4G, m) || !d.table_pages.push(m)) return false;
    out = {reinterpret_cast<uint32_t*>(m.cpu), m.bus};
    return true;
}

bool fe_idle(const Device& d) { return d.rd(hi::kIdleState) & hi::kIdleFe; }

} // namespace

uint64_t Device::now_us() const { return usr::clock_us(*ring); }

bool dma_alloc(abi::IoRing& ring, uint64_t bytes, uint64_t below, Dma& out) {
    bytes = (bytes + kPage - 1) & ~uint64_t{kPage - 1};
    if (!usr::dma_alloc_wc(ring, bytes, below, out.cpu, out.bus)) return false;
    out.bytes = bytes;
    return true;
}

bool Device::fe_addr(const Dma& m, uint32_t& gpu) {
    if (id.mmu_version() == 1) {
        if (m.bus < memory_base || m.bus + m.bytes - memory_base > k2G) return false;
        gpu = static_cast<uint32_t>(m.bus - memory_base);
        return true;
    }
    const uint64_t at = va.alloc(m.bytes, kPage);
    gpu::Vec<uint64_t> bus;
    if (!at || !bus.resize(m.bytes / kPage)) return false;
    for (uint64_t i = 0; i < m.bytes / kPage; ++i) bus[i] = m.bus + i * kPage;
    if (!v2.map(at, bus.data(), static_cast<uint32_t>(bus.size()), false)) return va.release(at, m.bytes), false;
    gpu = static_cast<uint32_t>(at);
    return true;
}

bool identify(Device& d) {
    const IdentRegs r = read_ident_regs([&](uint32_t reg) { return d.rd(reg); });
    if (!decode_ident(r, d.id)) return false;
    // Linux etnaviv_gpu.c etnaviv_gpu_init: VG cores with FE2.0 are not GPUs of this kind
    if (d.id.has(Feat::kPipeVg) && d.id.has(Feat::kFe20)) return false;
    return true;
}

// Linux etnaviv_gpu.c:534-650
bool reset(Device& d) {
    const uint64_t end = d.now_us() + 1000000;
    const uint32_t mask = d.id.idle_mask();
    while (d.now_us() < end) {
        d.pwr(pm::kPowerControls, 0);
        d.pwr(pm::kPulseEater, pm::kPulseEaterBase | 1u << 17);
        d.pwr(pm::kPulseEater, pm::kPulseEaterBase | 1u << 17 | 1u);
        uint32_t control = hi::fscale(64);
        load_clock(d, control);
        control |= hi::kIsolateGpu;
        d.wr(hi::kClockControl, control);
        d.wr(hi::kClockControl, control | hi::kSoftReset);
        delay_us(d, 20);
        d.wr(hi::kClockControl, control);
        control &= ~hi::kIsolateGpu;
        d.wr(hi::kClockControl, control);
        if ((d.rd(hi::kIdleState) & mask) != mask) continue;
        control = d.rd(hi::kClockControl);
        if (!(control & hi::kIdle3d) || !(control & hi::kIdle2d)) continue;
        if (d.id.mmu_version() == 2 && (d.rd(mmu2::kControl) & mmu2::kEnable)) continue;
        d.wr(hi::kClockControl, control & ~hi::kDisableDebugRegs);
        load_clock(d, (d.rd(hi::kClockControl) & ~hi::fscale(0x7f)) | hi::fscale(64));
        return true;
    }
    return false;
}

// Linux etnaviv_gpu.c:652-831: module clock gating with the cores' exceptions, AXI cache attributes, pulse eater
void hw_init(Device& d) {
    const Ident& id = d.id;
    if ((id.is(0x320, 0x5007) || id.is(0x320, 0x5220)) && d.rd(hi::kChipTime) != 0x2062400) {
        const uint32_t dbg = d.rd(mc::kDebugMemory) & ~0xffu;
        d.wr(mc::kDebugMemory, dbg | (id.revision == 0x5007 ? 0x0c : 0x08));
    }
    uint32_t ppc = d.prd(pm::kPowerControls) | pm::kEnableModuleClockGating;
    if (id.revision == 0x4301 || id.revision == 0x4302) ppc |= pm::kDisableStallGating;
    d.pwr(pm::kPowerControls, ppc);
    uint32_t pmc = d.prd(pm::kModuleControls);
    if (id.model >= 0x400 && id.model != 0x420 && !id.has(Feat::kBugFixes12)) pmc |= pm::kNoGatingPa;
    if (id.revision < 0x5000 && id.has(Feat::kHz) && !id.has(Feat::kDisablePeGating)) pmc |= pm::kNoGatingPe;
    if (id.revision < 0x5422) pmc |= 1u << 15;
    if (id.is(0x4000, 0x5222) || id.is(0x2000, 0x5108) || id.is(0x7000, 0x6202) || id.is(0x7000, 0x6203))
        pmc |= pm::kNoGatingTx;
    if (id.is(0x7000, 0x6202)) pmc |= pm::kNoGatingSe | pm::kNoGatingRa;
    if (id.is(0x8000, 0x7200) || id.is(0x8000, 0x8002) || id.is(0x9200, 0x6304)) pmc |= 1u << 10; // SH_EU
    d.pwr(pm::kModuleControls, pmc | pm::kNoGatingRaHz | pm::kNoGatingRaEz);
    // Cacheable, no allocate: the i.MX6 locks up otherwise
    d.wr(hi::kAxiConfig, hi::axi_cache(2, 2));
    if (id.is(0x2000, 0x5108)) d.wr(mc::kBusConfig, (d.rd(mc::kBusConfig) & ~0xffu) | 1u);
    uint32_t pe = pm::kPulseEaterBase;
    if (id.is(0x4000, 0x5208) || id.is(0x4000, 0x5222)) pe |= 1u << 23;
    if (id.is(0x1000, 0x5039) || id.is(0x1000, 0x5040)) pe = (pe & ~(1u << 16)) | 1u << 17;
    if (id.revision > 0x5420 && id.has(Feat::kPipe3d)) pe = d.prd(pm::kPulseEater) | 1u << 18;
    d.pwr(pm::kPulseEater, pe);
    d.wr(hi::kIntrEnable, ~0u);
}

bool mmu_init(Device& d) {
    abi::IoRing& ring = *d.ring;
    const bool blt = d.id.has(Feat::kBltEngine);
    if (!dma_alloc(ring, kPage, k4G, d.safe) || !dma_alloc(ring, Ring::bytes(blt), k4G, d.ring_mem)) return false;
    for (uint32_t i = 0; i < kPage / 4; ++i) reinterpret_cast<uint32_t*>(d.safe.cpu)[i] = abi::cpu_to_le32(kSafeFill);
    if (d.id.mmu_version() == 1) {
        // The FE reads through the linear window; it moves when the ring lies above 2 GiB, and the TS of MC1.0 cores
        // ignores the move (Linux etnaviv_gpu.c etnaviv_gpu_init)
        if (d.ring_mem.bus + d.ring_mem.bytes > k2G) {
            d.memory_base = d.ring_mem.bus & ~(k128M - 1);
            if (d.id.has(Feat::kPipe3d) && !d.id.has(Feat::kMc20)) d.id.feat[0] &= ~1u;
        }
        if (!dma_alloc(ring, uint64_t{abi::kDmaAllocMaxPages} * kPage, k4G, d.v1_table)) return false;
        d.v1.init(reinterpret_cast<uint32_t*>(d.v1_table.cpu), d.v1_table.bus, static_cast<uint32_t>(d.v1_table.bytes / 4),
                  d.safe.bus);
        if (!d.va.init(d.v1.va_base(), d.v1.va_limit() - d.v1.va_base())) return false;
    } else {
        // Secure mode (page table array) is not implemented; Linux needs it with both security features
        if (d.id.has(Feat::kBitSecurity) && d.id.has(Feat::kSecurityAhb)) return false;
        if (!d.v2.init(table_page, &d) || !d.va.init(uint64_t{1} << 20, d.v2.va_limit() - (uint64_t{1} << 20))) return false;
    }
    if (!d.fe_addr(d.ring_mem, d.ring_gpu)) return false;
    d.fe.init(reinterpret_cast<uint32_t*>(d.ring_mem.cpu), static_cast<uint32_t>(d.ring_mem.bytes / 4), d.ring_gpu,
              d.wait_cycles, blt);
    return true;
}

bool start(Device& d) {
    if (d.id.mmu_version() == 1) {
        const uint32_t base = static_cast<uint32_t>(d.memory_base), table = static_cast<uint32_t>(d.v1.table_bus());
        constexpr uint32_t kBases[] = {mc::kBaseRa, mc::kBaseFe, mc::kBaseTx, mc::kBasePez, mc::kBasePe};
        constexpr uint32_t kTables[] = {mc::kMmuFePageTable, mc::kMmuTxPageTable, mc::kMmuPePageTable, mc::kMmuPezPageTable,
                                        mc::kMmuRaPageTable};
        for (uint32_t r : kBases) d.wr(r, base);
        for (uint32_t r : kTables) d.wr(r, table);
    } else if (!(d.rd(mmu2::kControl) & mmu2::kEnable)) {
        // The FE loads the master table from bus addresses before the MMU is on (Linux etnaviv_iommu_v2.c)
        Cmds c(reinterpret_cast<uint32_t*>(d.ring_mem.cpu), static_cast<uint32_t>(d.ring_mem.bytes / 4),
               static_cast<uint32_t>(d.ring_mem.bus));
        mmu2_config(c, d.id.has(Feat::kPipe3d), d.id.has(Feat::kPipe2d), static_cast<uint32_t>(d.v2.mtlb_bus()),
                    static_cast<uint32_t>(d.safe.bus));
        usr::dma_wmb();
        d.wr(fe::kCommandAddress, static_cast<uint32_t>(d.ring_mem.bus));
        d.wr(fe::kCommandControl, fe::kCommandEnable | (c.words() + 1) / 2);
        if (!poll(d, 100000, [&] { return fe_idle(d); })) return false;
        d.wr(mmu2::kControl, mmu2::kEnable);
    }
    const uint32_t prefetch = d.fe.start();
    usr::dma_wmb();
    d.wr(fe::kCommandAddress, d.ring_gpu);
    d.wr(fe::kCommandControl, fe::kCommandEnable | prefetch);
    d.last_progress_us = d.now_us();
    return true;
}

uint64_t submit(Device& d, uint32_t* cmd_cpu, uint32_t cmd_gpu, uint32_t cmd_words) {
    if (d.lost) return 0;
    if (d.next_seq - 1 - d.done_seq >= kEvents && !wait(d, d.next_seq - kEvents, kHangUs * 2)) return 0;
    const uint64_t seq = d.next_seq;
    const uint32_t event = static_cast<uint32_t>(seq % kEvents);
    MmuFlush flush;
    if (d.tlb_dirty) flush = {d.id.mmu_version(), static_cast<uint32_t>(d.v2.mtlb_bus())};
    if (!d.fe.queue(cmd_cpu, cmd_gpu, cmd_words, event, true, flush)) return 0;
    d.tlb_dirty = false;
    if (d.next_seq - 1 == d.done_seq) d.last_progress_us = d.now_us();
    d.ev_seq[event] = seq, ++d.next_seq;
    return seq;
}

void progress(Device& d) {
    if (!d.ready) return;
    const uint32_t intr = d.rd(hi::kIntrAck);
    if (intr & hi::kIntrAxiBusError) ++d.axi_errors;
    if (intr & hi::kIntrMmuException) {
        ++d.mmu_faults;
        d.last_fault_status = d.id.mmu_version() == 2 ? d.rd(mmu2::kStatus) : 0;
        d.last_fault_addr = d.id.mmu_version() == 2 ? d.rd(mmu2::exception_addr(0)) : 0;
        recover(d, "MMU fault");
        return;
    }
    for (uint32_t bits = intr & hi::kIntrEvents; bits; bits &= bits - 1) {
        const uint32_t e = static_cast<uint32_t>(__builtin_ctz(bits));
        if (e < kEvents && d.ev_seq[e] > d.done_seq) d.done_seq = d.ev_seq[e], d.last_progress_us = d.now_us();
    }
    if (d.done_seq + 1 >= d.next_seq) return;
    const uint32_t dma = d.rd(fe::kDmaAddress);
    const uint64_t now = d.now_us();
    if (dma != d.last_dma) d.last_dma = dma, d.last_progress_us = now;
    else if (now - d.last_progress_us > kHangUs) recover(d, "no progress");
}

bool passed(const Device& d, uint64_t seq) { return seq <= d.done_seq; }

bool wait(Device& d, uint64_t seq, uint64_t timeout_us) {
    const uint64_t t0 = d.now_us();
    for (;;) {
        progress(d);
        if (passed(d, seq)) return usr::dma_rmb(), !d.lost;
        const uint64_t now = d.now_us();
        if (d.lost || now - t0 >= timeout_us) return false;
        uint64_t left = (timeout_us - (now - t0)) / 1000u + 1u;
        if (left > 100) left = 100; // the hang check runs while the line is quiet
        if (d.irq_claimed)
            (void)usr::ring_call(*d.ring, usr::make_sqe(abi::OpCode::kIrqWait, d.irq, 0, 0, static_cast<uint32_t>(left), 0));
        else
            usr::sleep_ms(*d.ring, 1);
    }
}

bool recover(Device& d, const char* why) {
    usr::KlogLine(*d.ring).s("vivante-gc: reset after ").s(why).s(" at FE 0x").x(d.rd(fe::kDmaAddress), 8)
        .s(" idle 0x").x(d.rd(hi::kIdleState), 8);
    const uint64_t hung = d.done_seq + 1, last = d.next_seq - 1;
    d.done_seq = d.next_seq - 1;
    d.lost = !(reset(d) && (hw_init(d), start(d)));
    // gpu-srv learns which submits the reset took; without a working ring the driver gives it up
    if (d.fbdev) {
        d.fbdev->hw_lost = d.lost;
        if (d.fbdev->gpu_reset) d.fbdev->gpu_reset(d.fbdev, {!d.lost, true, 0u, static_cast<uint32_t>(hung), static_cast<uint32_t>(last)});
    }
    return !d.lost;
}

void log_ident(const Device& d) {
    const Ident& id = d.id;
    usr::KlogLine l(*d.ring);
    l.s("vivante-gc: GC").x(id.model, 4).s(" rev 0x").x(id.revision, 4).s(" product 0x").x(id.product_id);
    id.halti() < 0 ? l.s(" pre-halti") : l.s(" halti ").u(static_cast<uint32_t>(id.halti()));
    l.s(" MMUv").u(id.mmu_version()).s(" pipes ").u(id.pixel_pipes).s(" shader cores ").u(id.shader_core_count)
        .s(" instructions ").u(id.instruction_count).s(id.from_hwdb ? " (hwdb)" : "");
}

} // namespace fb::viv
