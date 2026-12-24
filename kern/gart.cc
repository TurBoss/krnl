// kDevMapAgpGart: the AGP GART of the host bridge for the driver of a bound AGP display device
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The kernel allocates and writes the translation table; a driver binds pages of shared memory it pinned for DMA. Each
// bound page holds a reference of its object until it is unbound. Without an IOMMU the bound bus master reaches all
// memory anyway, so the GART adds no reach; it only must not point at pages that went back to the allocator.

#include "internal.h"
#include "agp.h"

namespace kern_int {

namespace {

struct Gart {
    uint32_t pid = 0;
    int32_t dev = -1;     // g_pci_devs index of the display device
    uint8_t dev_cap = 0, bridge_cap = 0;
    kern::agp::Bridge bridge{};
    const kern::agp::Ops* ops = nullptr;
    hal::PhysAddr table = 0, tags = 0, scratch = 0;
    size_t pages = 0;     // of the table and of the tags each
    uint64_t aper_pa = 0, aper_cpu = 0, aper_size = 0;
    kern::agp::Table t;
};
Gart g_gart;

uint8_t agp_cap(const PciDevice& d) {
    if (!d.caps_ptr) return 0;
    uint8_t cp = d.caps_ptr;
    for (int hops = 0; hops < 48 && cp >= 0x40u; ++hops) {
        const uint32_t w = g_hal->pci_read32(d.bus, d.slot, d.func, cp);
        if ((w & 0xffu) == abi::kPciCapIdAgp) return cp;
        const uint8_t next = static_cast<uint8_t>(w >> 8 & 0xfcu);
        if (next == cp) break;
        cp = next;
    }
    return 0;
}

int32_t find_dev(uint64_t bdf) {
    for (size_t i = 0; i < g_pci_devs.size(); ++i) {
        const PciDevice& d = g_pci_devs[i];
        if (abi::pci_encode_bdf(d.bus, d.slot, d.func) == bdf) return static_cast<int32_t>(i);
    }
    return -1;
}

const PciDevice* host_bridge() {
    for (const PciDevice& d : g_pci_devs)
        if (d.bus == 0 && d.slot == 0 && d.func == 0 && d.cls == abi::kPciClassBridge && d.sub == 0) return &d;
    return nullptr;
}

template <class T> T* direct(hal::PhysAddr pa) { return reinterpret_cast<T*>(kern::PageHeap::direct_base + static_cast<uintptr_t>(pa)); }

// After entries changed: out of the CPU caches, then out of the bridge's
void sync(uint32_t page, uint32_t n) {
    if (g_hal->cache_clean) {
        g_hal->cache_clean(g_gart.table + uint64_t{page} * 4u, uint64_t{n} * 4u);
        cache_wb_other_cpus();
    }
    g_gart.ops->flush(*g_hal, g_gart.bridge);
}

void unbind(uint32_t page, uint32_t n) {
    g_gart.t.clear(page, n);
    sync(page, n);
    g_gart.t.untag(page, n, [](uint32_t shm, uint32_t pages) { shm_unref(shm, pages); });
}

void free_tables() {
    if (g_gart.table) g_pmm.free_contiguous(g_gart.table, g_gart.pages);
    if (g_gart.tags) g_pmm.free_contiguous(g_gart.tags, g_gart.pages);
    if (g_gart.scratch) g_pmm.free_page(g_gart.scratch);
}

// Everything bound goes, then AGP and translation are off: the device first, then the bridge
void revoke() {
    if (!g_gart.pid) return;
    const kern::agp::Bridge& b = g_gart.bridge;
    unbind(0, g_gart.t.count());
    if (g_gart.dev >= 0 && static_cast<size_t>(g_gart.dev) < g_pci_devs.size()) {
        const PciDevice& d = g_pci_devs[static_cast<size_t>(g_gart.dev)];
        g_hal->pci_write32(d.bus, d.slot, d.func, static_cast<uint16_t>(g_gart.dev_cap + kern::agp::kCapCommand), 0);
    }
    g_hal->pci_write32(b.bus, b.slot, b.func, static_cast<uint16_t>(g_gart.bridge_cap + kern::agp::kCapCommand), 0);
    g_gart.ops->disable(*g_hal, b);
    free_tables();
    kwrite("[kern] agp: GART of pid %u off\n", g_gart.pid);
    g_gart = Gart{};
}

int32_t enable(Task* t, const PciDevice& d, int32_t dev, abi::AgpGart& a) {
    if (g_gart.pid) return g_gart.pid == t->pid ? abi::kErrExists : abi::kErrBusy;
    const uint8_t dev_cap = d.cls == abi::kPciClassDisplay ? agp_cap(d) : 0;
    if (!dev_cap) return abi::kErrNotImpl;
    const PciDevice* br = host_bridge();
    const kern::agp::Chipset* cs = br ? kern::agp::chipset(br->vendor, br->device) : nullptr;
    const uint8_t br_cap = cs ? agp_cap(*br) : 0;
    const kern::pci::Bar& bar = br ? br->bars[0] : d.bars[0];
    if (!br_cap || !bar.addr || bar.size < g_boot->page_size || (bar.flags & abi::kPciBarIo) || bar.addr + bar.size > cs->ops->reach)
        return abi::kErrNoEnt;
    const uint64_t aper_cpu = g_boot->pci_mem_phys + bar.addr;
    {
        kern::SpinLockGuard guard(g_dev_map_lock);
        for (const DevMapping& m : g_dev_maps)
            if (m.pa < aper_cpu + bar.size && aper_cpu < m.pa + m.bytes) return abi::kErrBusy;
    }
    // AGP pages are 4 KiB whatever the CPU's are
    const uint32_t count = static_cast<uint32_t>(bar.size / 4096u);
    const size_t pages = (size_t{count} * 4u + kern::Pmm::kPageSize - 1u) / kern::Pmm::kPageSize;
    Gart g{};
    // below 4 GiB for the chipset; the PMM holds only pages of the direct map (i386: hal/x86/pc-bios/hal.cc clips RAM at kPhysMapSize)
    const hal::PhysAddr below = cs->ops->reach;
    g.table = g_pmm.alloc_contiguous_below(pages, below, 0, kern::PageUse::kKernel);
    g.tags = g_pmm.alloc_contiguous_below(pages, below, 0, kern::PageUse::kKernel);
    g.scratch = g_pmm.alloc_contiguous_below(1, below, 0, kern::PageUse::kKernel);
    g.pages = pages;
    if (!g.table || !g.tags || !g.scratch) {
        g_gart = g, free_tables(), g_gart = Gart{};
        return abi::kErrNoMem;
    }
    g_hal->phys_zero(g.scratch, kern::Pmm::kPageSize);
    g.ops = cs->ops, g.bridge = {br->bus, br->slot, br->func}, g.dev = dev, g.dev_cap = dev_cap, g.bridge_cap = br_cap;
    g.aper_pa = bar.addr, g.aper_cpu = aper_cpu, g.aper_size = bar.size;
    g.t.init(cs->ops, direct<uint32_t>(g.table), direct<uint32_t>(g.tags), count, g.scratch);
    if (g_hal->cache_clean) {
        g_hal->cache_clean(g.scratch, kern::Pmm::kPageSize), g_hal->cache_clean(g.table, size_t{count} * 4u);
        cache_wb_other_cpus();
    }
    const uint32_t cmd = kern::agp::command(g_hal->pci_read32(br->bus, br->slot, br->func, static_cast<uint16_t>(br_cap + kern::agp::kCapStatus)),
                                            g_hal->pci_read32(d.bus, d.slot, d.func, static_cast<uint16_t>(dev_cap + kern::agp::kCapStatus)), a.mode);
    if (!cmd) {
        g_gart = g, free_tables(), g_gart = Gart{};
        return abi::kErrNotImpl;
    }
    cs->ops->enable(*g_hal, g.bridge, g.table);
    g_hal->pci_write32(br->bus, br->slot, br->func, static_cast<uint16_t>(br_cap + kern::agp::kCapCommand), cmd);
    g_hal->pci_write32(d.bus, d.slot, d.func, static_cast<uint16_t>(dev_cap + kern::agp::kCapCommand), cmd);
    g.pid = t->pid;
    g_gart = g;
    a.aper_pa = g.aper_pa, a.aper_size = g.aper_size, a.command = cmd;
    kwrite("[kern] agp: %s GART for %02x:%02x.%u, aperture 0x%llx %llu KiB, command 0x%x\n", cs->name, d.bus, d.slot, d.func,
           static_cast<unsigned long long>(g.aper_pa), static_cast<unsigned long long>(g.aper_size >> 10), cmd);
    return abi::kErrOk;
}

// Pages of shared memory the caller pinned for DMA itself (checked before); each takes a reference of the object
int32_t bind(const abi::AgpGart& a) {
    if (!g_gart.t.in_range(a.page, a.count)) return abi::kErrInval;
    if (!g_gart.t.unbound(a.page, a.count)) return abi::kErrBusy;
    const uint32_t per = g_boot->page_size / 4096u; // AGP pages in a CPU page
    {
        kern::SpinLockGuard sg(g_shm_lock);
        ShmObject* o = shm_obj_locked(a.shm);
        const uint64_t agp_pages = o ? uint64_t{o->npages} * per : 0;
        if (!o || o->lazy || a.shm_page >= agp_pages || a.count > agp_pages - a.shm_page) return abi::kErrInval;
        auto pa = [&](uint32_t i) {
            const uint64_t at = a.shm_page + i;
            return o->page(static_cast<size_t>(at / per)) + static_cast<hal::PhysAddr>(at % per) * 4096u;
        };
        for (uint32_t i = 0; i < a.count; ++i)
            if (pa(i) + 4096u > g_gart.ops->reach) return abi::kErrInval;
        o->refs += a.count;
        g_gart.t.bind(a.page, a.count, a.shm, pa);
    }
    sync(a.page, a.count);
    return abi::kErrOk;
}

} // namespace

int32_t agp_gart_op(Task* t, const abi::Sqe& sqe) {
    abi::AgpGart a{};
    if (sqe.len < sizeof(a) || !copy_from_user(&a, static_cast<hal::VirtAddr>(sqe.addr), sizeof(a))) return abi::kErrInval;
    if (!g_hal->pci_read32 || !g_hal->pci_write32) return abi::kErrNotImpl;
    const int32_t dev = find_dev(sqe.aux[0]);
    if (dev < 0) return abi::kErrNoEnt;
    const PciDevice& d = g_pci_devs[static_cast<size_t>(dev)];
    if (d.owner_pid != t->pid) return abi::kErrPerm;
    if (a.action == abi::kAgpGartEnable) {
        const int32_t rc = enable(t, d, dev, a);
        return rc == abi::kErrOk && !copy_to_user(static_cast<hal::VirtAddr>(sqe.addr), &a, sizeof(a)) ? abi::kErrPerm : rc;
    }
    if (a.action == abi::kAgpGartBind) {
        const kern::ShmRef* r = process_of(t).vm.shm(a.shm);
        if (!r || !r->owned || !r->dma) return abi::kErrPerm;
    }
    if (!g_gart.pid) return abi::kErrNoEnt;
    if (g_gart.pid != t->pid || g_gart.dev != dev) return abi::kErrPerm;
    switch (a.action) {
    case abi::kAgpGartBind: return bind(a);
    case abi::kAgpGartUnbind:
        if (!g_gart.t.in_range(a.page, a.count)) return abi::kErrInval;
        unbind(a.page, a.count);
        return abi::kErrOk;
    case abi::kAgpGartDisable: revoke(); return abi::kErrOk;
    default: return abi::kErrInval;
    }
}

// The display device loses its driver: the GART goes with it
void agp_gart_unbound(const PciDevice& d) {
    if (g_gart.pid && g_gart.dev >= 0 && &g_pci_devs[static_cast<size_t>(g_gart.dev)] == &d) revoke();
}

// Whether CPU addresses [pa, pa + bytes) meet the aperture of the GART of another process
bool agp_aperture_closed(uint32_t pid, uint64_t pa, uint64_t bytes) {
    return g_gart.pid && g_gart.pid != pid && pa < g_gart.aper_cpu + g_gart.aper_size && g_gart.aper_cpu < pa + bytes;
}

} // namespace kern_int
