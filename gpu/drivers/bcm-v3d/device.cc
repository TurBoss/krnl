// Broadcom V3D power, identification, MMU and interrupts
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/device.h"
#include "drivers/bcm-v3d/power.h"
#include "abi/platform.h"
#include "common/klog.h"
#include "common/ring_client.h"
#include "hal/bcm_mbox.h"

namespace fb::v3d {

uint64_t Device::now_us() const { return usr::clock_us(*ring); }

namespace {

template <class Pred> bool wait(const Device& d, uint32_t us, Pred done) {
    const uint64_t end = d.now_us() + us;
    for (;;) {
        if (done()) return true;
        if (d.now_us() > end) return done();
    }
}

// Firmware clock property: 12 bytes of id, value and a third word (Linux clk-raspberrypi.c)
bool clock_property(Device& d, uint32_t tag, uint32_t& value, uint32_t third = 0) {
    volatile uint32_t* b = reinterpret_cast<volatile uint32_t*>(d.mbox_buf.cpu);
    const uint32_t msg[9] = {9u * 4u, 0, tag, 12u, 0, d.soc->fw_clock, value, third, 0};
    for (uint32_t i = 0; i < 9; ++i) b[i] = msg[i];
    const bool ok = hal::bcm::mbox_call(d.mbox, b, d.mbox_buf.bus, hal::bcm::kVcBusAliasUncached, hal::bcm::kMboxPropCh,
                                        usr::mmio_le_r32, usr::mmio_le_w32, usr::io_mb, usr::io_mb);
    if (!ok || !(b[4] & hal::bcm::kMboxRespOk) || b[5] != d.soc->fw_clock) return false;
    value = b[6];
    return true;
}

// As the Linux firmware clock driver prepares a clock it runs at the highest rate
bool fw_clock(Device& d, bool on) {
    if (!d.soc->fw_clock) return true;
    uint32_t rate = 0;
    if (!on) {
        if (clock_property(d, hal::bcm::kTagGetMinClockRate, rate)) (void)clock_property(d, hal::bcm::kTagSetClockRate, rate);
        uint32_t state = 0;
        return clock_property(d, hal::bcm::kTagSetClockState, state);
    }
    uint32_t state = 1;
    if (!clock_property(d, hal::bcm::kTagSetClockState, state)) return false;
    if (!clock_property(d, hal::bcm::kTagGetMaxClockRate, rate) || !rate) return false;
    return clock_property(d, hal::bcm::kTagSetClockRate, rate);
}

struct PowerIo {
    Device& d;
    uint32_t pm_rd(uint32_t r) { return usr::mmio_le_r32(d.pm + r); }
    void pm_wr(uint32_t r, uint32_t v) { usr::mmio_le_w32(d.pm + r, v); }
    uint32_t asb_rd(uint32_t r) { return usr::mmio_le_r32(d.win + d.soc->asb + r); }
    void asb_wr(uint32_t r, uint32_t v) { usr::mmio_le_w32(d.win + d.soc->asb + r, v); }
    uint32_t sms_rd(uint32_t r) { return usr::mmio_le_r32(d.win + d.soc->sms + r); }
    void sms_wr(uint32_t r, uint32_t v) { usr::mmio_le_w32(d.win + d.soc->sms + r, v); }
    bool clock(bool on) { return fw_clock(d, on); }
    uint64_t now_us() { return d.now_us(); }
    void delay_us(uint32_t us) {
        const uint64_t end = now_us() + us;
        while (now_us() <= end) {}
    }
};

void init_core(Device& d) {
    d.core_wr(core::kL2tFlushStart, 0);
    d.core_wr(core::kL2tFlushEnd, ~0u);
}

// No AXI transfers of the GMP in flight (Linux v3d_idle_axi)
bool idle_axi(Device& d) {
    const bool hub = d.ver() >= 71;
    const uint32_t cfg = hub ? hub::kGmpCfg71 : core::kGmpCfg42, sts = hub ? hub::kGmpStatus71 : core::kGmpStatus42;
    hub ? d.hub_wr(cfg, core::kGmpCfgStopReq) : d.core_wr(cfg, core::kGmpCfgStopReq);
    return wait(d, 100000, [&] { return !((hub ? d.hub_rd(sts) : d.core_rd(sts)) & core::kGmpStatusIdleMask); });
}

} // namespace

bool dma_alloc(abi::IoRing& ring, uint64_t bytes, uint64_t below, Dma& out) {
    bytes = (bytes + pte::kPage - 1) & ~uint64_t{pte::kPage - 1};
    if (!bytes || bytes > uint64_t{abi::kDmaAllocMaxPages} * pte::kPage) return false;
    uint64_t pa = 0, va = 0;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, static_cast<uint32_t>(bytes), abi::kDmaWc, 0x3d0);
    q.aux[0] = reinterpret_cast<uintptr_t>(&pa), q.aux[1] = reinterpret_cast<uintptr_t>(&va), q.aux[2] = below;
    if (usr::ring_call(ring, q) != 0 || !pa || !va || (below && pa + bytes > below)) return false;
    out = {reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(va)), pa, bytes};
    __builtin_memset(out.cpu, 0, bytes);
    return true;
}

bool power_up(Device& d) {
    PowerIo io{d};
    d.powered = power_on(io, *d.soc);
    return d.powered;
}

bool power_down(Device& d, bool graceful) {
    PowerIo io{d};
    if (graceful && d.powered) irq_disable(d), (void)caches_clean(d), (void)idle_axi(d);
    const bool ok = power_off(io, *d.soc);
    if (ok) d.powered = false;
    return ok;
}

bool read_ident(Device& d) {
    for (uint32_t i = 0; i < 4; ++i) d.id.hub[i] = d.hub_rd(hub::kIdent0 + 4u * i);
    for (uint32_t i = 0; i < 3; ++i) d.id.core[i] = d.core_rd(core::kIdent0 + 4u * i);
    d.id.mmu_debug = d.hub_rd(hub::kMmuDebugInfo);
    return decode_ident(d.id) && d.id.ver == d.soc->ver && d.id.mmu;
}

// The table covers the VA space; a single contiguous allocation holds it, which bounds the space
bool mmu_init(Device& d, uint64_t ram_bytes) {
    const uint64_t most = uint64_t{abi::kDmaAllocMaxPages} * pte::kPage / 4u * pte::kPage - pte::kSuperPage;
    uint64_t va = ram_bytes < most ? ram_bytes : most;
    if (d.id.va_width && d.id.va_width < 64 && va > (uint64_t{1} << d.id.va_width)) va = uint64_t{1} << d.id.va_width;
    va &= ~uint64_t{pte::kSuperPage - 1};
    if (va < 16u * pte::kSuperPage) return false;
    const uint64_t reach = d.id.pa_width && d.id.pa_width < 64 ? uint64_t{1} << d.id.pa_width : pte::kMaxBus;
    const uint64_t below = reach < pte::kMaxBus ? reach : pte::kMaxBus;
    if (!dma_alloc(*d.ring, uint64_t{table_entries(va)} * 4u, below, d.table_mem)) return false;
    if (!dma_alloc(*d.ring, pte::kPage, below, d.scratch)) return false;
    d.table.attach(reinterpret_cast<uint32_t*>(d.table_mem.cpu), table_entries(va));
    d.va_bytes = va;
    return true;
}

// Linux v3d_mmu_set_page_table, with the address cap of the smaller table
void mmu_program(Device& d) {
    d.hub_wr(hub::kMmuPtPaBase, static_cast<uint32_t>(d.table_mem.bus >> 12));
    d.hub_wr(hub::kMmuAddrCap, hub::kMmuAddrCapEnable | addr_cap_mpage(d.va_bytes));
    d.hub_wr(hub::kMmuCtl, hub::kMmuEnable | hub::kMmuPtiEnable | hub::kMmuPtiAbort | hub::kMmuPtiInt | hub::kMmuWrvAbort |
                               hub::kMmuWrvInt | hub::kMmuCapAbort | hub::kMmuCapInt);
    d.hub_wr(hub::kMmuIllegalAddr, static_cast<uint32_t>(d.scratch.bus >> 12) | hub::kMmuIllegalEnable);
    d.hub_wr(hub::kMmucControl, hub::kMmucEnable);
    (void)mmu_flush(d);
}

bool mmu_flush(Device& d) {
    usr::io_mb();
    d.hub_wr(hub::kMmucControl, hub::kMmucFlush | hub::kMmucEnable);
    if (!wait(d, 100000, [&] { return !(d.hub_rd(hub::kMmucControl) & hub::kMmucFlushing); })) return false;
    d.hub_wr(hub::kMmuCtl, d.hub_rd(hub::kMmuCtl) | hub::kMmuTlbClear);
    return wait(d, 100000, [&] { return !(d.hub_rd(hub::kMmuCtl) & hub::kMmuTlbClearing); });
}

void irq_enable(Device& d) {
    d.core_wr(core::kIntClr, core::irqs(d.ver()));
    d.hub_wr(hub::kIntClr, hub::irqs(d.ver()));
    d.core_wr(core::kIntMskSet, ~core::irqs(d.ver()));
    d.core_wr(core::kIntMskClr, core::irqs(d.ver()));
    d.hub_wr(hub::kIntMskSet, ~hub::irqs(d.ver()));
    d.hub_wr(hub::kIntMskClr, hub::irqs(d.ver()));
}

void irq_disable(Device& d) {
    d.core_wr(core::kIntMskSet, ~0u);
    d.hub_wr(hub::kIntMskSet, ~0u);
    d.core_wr(core::kIntClr, core::irqs(d.ver()));
    d.hub_wr(hub::kIntClr, hub::irqs(d.ver()));
}

Irqs irq_service(Device& d) {
    Irqs r;
    r.core = d.core_rd(core::kIntSts);
    if (r.core) d.core_wr(core::kIntClr, r.core);
    r.hub = d.hub_rd(hub::kIntSts);
    if (r.hub) d.hub_wr(hub::kIntClr, r.hub);
    if (r.hub & hub::kIntMmu) {
        ++d.mmu_faults;
        d.last_fault_id = d.hub_rd(hub::kMmuVioId);
        d.last_fault_va = uint64_t{d.hub_rd(hub::kMmuVioAddr)} << (d.id.va_width > 32 ? d.id.va_width - 32 : 0);
        d.hub_wr(hub::kMmuCtl, d.hub_rd(hub::kMmuCtl)); // the fault bits clear when written back
    }
    return r;
}

void caches_invalidate(Device& d) {
    d.core_wr(core::kL2tCaCtl, core::kL2tFlush | core::kL2tModeFlush);
    d.core_wr(core::kSlcaCtl, core::kSlcaInvalidateAll);
}

bool caches_clean(Device& d) {
    bool ok = true;
    if (d.ver() < 71) ok = wait(d, 100000, [&] { return !(d.core_rd(core::kL2tCaCtl) & core::kL2tFlush); });
    d.core_wr(core::kL2tCaCtl, core::kL2tTmuWriteFlush);
    ok &= wait(d, 100000, [&] { return !(d.core_rd(core::kL2tCaCtl) & core::kL2tTmuWriteFlush); });
    d.core_wr(core::kL2tCaCtl, core::kL2tFlush | core::kL2tModeClean);
    return ok & wait(d, 100000, [&] { return !(d.core_rd(core::kL2tCaCtl) & core::kL2tFlush); });
}

// After power_up: the state that reset restores as well
bool hw_init(Device& d) {
    init_core(d);
    mmu_program(d);
    irq_enable(d);
    return true;
}

// 4.2 resets through its power domain, 7.1 through the sequencer as well (Linux v3d_reset)
bool reset(Device& d) {
    ++d.resets;
    irq_disable(d);
    bool ok = true;
    if (d.soc->sms) {
        PowerIo io{d};
        ok = sms_reset(io);
    }
    return ok && power_down(d, false) && power_up(d) && hw_init(d);
}

void log_ident(const Device& d) {
    usr::KlogLine(*d.ring).s("bcm-v3d: V3D ").u(d.id.ver / 10).s(".").u(d.id.ver % 10).s(" core ").u(d.id.core_ver)
        .s(" rev ").u(d.id.rev)
        .s(" cores ").u(d.id.cores).s(" qpus ").u(d.id.qpus).s(" tmus ").u(d.id.tmus).s(" vpm ").u(d.id.vpm_bytes)
        .s(" pa ").u(d.id.pa_width).s(" va ").u(d.id.va_width).s(d.id.tfu ? " tfu" : "");
}

} // namespace fb::v3d
