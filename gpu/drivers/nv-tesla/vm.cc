// NVIDIA Tesla memory setup: VRAM sizing, driver heaps, BAR1 identity window and the channel GPU VM
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// nouveau nvkm/subdev/fb/{ramnv50,rammcp77}.c (VRAM size), bar/nv50.c (BAR VM) and mmu/vmmnv50.c (PDE/PTE).

#include "nvt.h"
#include "core/mem.h"

namespace fb::nvt {
namespace {

constexpr uint64_t kPage = 64 * 1024;       // 64 KiB pages: nv50_vmm_desc_16
constexpr uint64_t kPdeSpan = 512ull << 20; // one PDE per 512 MiB
constexpr uint64_t kPgtSize = (kPdeSpan / kPage) * 8;
constexpr uint64_t kGpuPoolMin = 48ull << 20; // channel, page tables, 3D colour/depth copies, TLS
constexpr uint32_t kBarMemSize = 0x20000;
constexpr uint32_t kBar2Obj = 0x8000, kBar1Obj = 0x8020; // context DMAs inside the BAR instance block
constexpr uint64_t kBar2Base = 0x0100000000ull;

void wr64(Device& d, uint64_t vram, uint64_t v) {
    d.vwr32(vram, static_cast<uint32_t>(v));
    d.vwr32(vram + 4, static_cast<uint32_t>(v >> 32));
}

// nv50_vmm_valid(): VALID, aperture (0 VRAM, 3 non-coherent system for IGP stolen memory), storage type 46:40.
uint64_t pte(const Device& d, uint64_t vram, uint32_t kind) {
    const uint64_t k = uint64_t{kind & 0x7f} << 40;
    if (d.chip->igp) return (d.stolen + vram) | k | 3u << 4 | 1;
    return vram | k | 1;
}

// One page table per 512 MiB: PDE 0x1 (64 KiB pages, VRAM target) | table address (nv50_vmm_pde).
bool map_linear(Device& d, gpu::Vec<Mem>& pgts, uint64_t va, uint64_t vram, uint64_t len, uint32_t kind = 0) {
    for (uint64_t off = 0; off < len; off += kPage) {
        const uint64_t v = va + off, idx = v / kPdeSpan;
        while (pgts.size() <= idx && pgts.push(Mem{})) {
        }
        if (pgts.size() <= idx) return false;
        Mem& t = pgts[idx];
        if (!t) {
            t = d.alloc(d.gpu_heap, kPgtSize, 0x1000);
            if (!t) return false;
            d.vfill(t);
        }
        wr64(d, t.vram + ((v % kPdeSpan) / kPage) * 8, pte(d, vram + off, kind));
    }
    return true;
}

// nv50_bar_oneinit() BAR context DMA: VM target (0x7fc00000), limit/start split 32 + 8 bits.
void ctxdma(Device& d, uint64_t at, uint64_t start, uint64_t limit) {
    d.vwr32(at + 0x00, 0x7fc00000);
    d.vwr32(at + 0x04, static_cast<uint32_t>(limit));
    d.vwr32(at + 0x08, static_cast<uint32_t>(start));
    d.vwr32(at + 0x0c, static_cast<uint32_t>(limit >> 32) << 24 | static_cast<uint32_t>(start >> 32));
    d.vwr32(at + 0x10, 0);
    d.vwr32(at + 0x14, 0);
}

void join(Device& d, const gpu::Vec<Mem>& pgts, uint64_t inst) {
    for (size_t i = 0; i < pgts.size(); ++i)
        if (pgts[i]) wr64(d, inst + d.chip->pd_offset + i * 8, pgts[i].vram | 0x1);
}

} // namespace

void vm_join(Device& d, uint64_t inst) { join(d, d.vm->gpu, inst); }

// nv50_vmm_flush(): per-engine TLB invalidate (0x00 GR, 0x06 BAR, 0x08 MPEG...).
void vm_flush(Device& d, uint32_t engine) {
    d.bar_flush();
    d.mmio.wr(0x100c80, engine << 16 | 1);
    (void)d.mmio.wait_eq(0x100c80, 1, 0);
}

// nv50_vmm_pde() 4 KiB page table of 64 KiB (0x3 | 0x60, VRAM target) spanning 32 MiB; PTEs with aperture 2
// (snooped host memory, nv50_vmm_valid). The channel instance block takes the PDE directly.
bool vm_map_sys(Device& d, uint64_t off, uint64_t phys, uint64_t bytes) {
    constexpr uint64_t kSysPage = 4096, kSysPgt = 0x10000, kSpan = kSysPgt / 8 * kSysPage;
    if (!bytes || ((phys | off) & (kSysPage - 1)) || off > kSpan || bytes > kSpan - off || !d.chan.inst) return false;
    Mem& t = d.vm->sys;
    if (!t) {
        if (!(t = d.alloc(d.gpu_heap, kSysPgt, 0x1000))) return false;
        d.vfill(t);
    }
    for (uint64_t o = 0; o < bytes; o += kSysPage) wr64(d, t.vram + (off + o) / kSysPage * 8, (phys + o) | 2u << 4 | 1);
    wr64(d, d.chan.inst.vram + d.chip->pd_offset + kVmSysBase / kPdeSpan * 8, t.vram | 0x60 | 0x3);
    vm_flush(d, 0x00);
    return true;
}

uint64_t vm_view(Device& d, uint32_t kind) {
    constexpr uint32_t n = sizeof(kKindViews);
    static_assert(kVmViewBase + n * kVmViewSpan <= (1ull << 40), "channel VM");
    uint32_t i = 0;
    while (i < n && kKindViews[i] != kind) ++i;
    if (i == n || !d.chan.inst) return 0;
    const uint64_t va = kVmViewBase + i * kVmViewSpan;
    if (d.vm->views >> i & 1) return va;
    if (!map_linear(d, d.vm->gpu, va, 0, d.vm_end, kind)) return 0;
    join(d, d.vm->gpu, d.chan.inst.vram);
    vm_flush(d, 0x00);
    d.vm->views |= 1u << i;
    return va;
}

void vm_unmap_sys(Device& d, uint64_t off, uint64_t bytes) {
    constexpr uint64_t kSysPage = 4096;
    const Mem& t = d.vm->sys;
    if (!t) return;
    for (uint64_t o = 0; o < bytes; o += kSysPage) wr64(d, t.vram + (off + o) / kSysPage * 8, 0);
    vm_flush(d, 0x00);
}

// A word written through PRAMIN must appear at the same offset in BAR1.
bool cpu_shows_vram(Device& d, volatile uint8_t* cpu, uint64_t vram) {
    const uint32_t keep = d.pramin.rd32(vram);
    d.pramin.wr32(vram, 0x5a3c96e1);
    d.bar_flush();
    const uint32_t seen = abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(cpu));
    d.pramin.wr32(vram, keep);
    return seen == 0x5a3c96e1;
}

bool bar1_linear(Device& d, uint64_t at) {
    at &= ~3ull;
    return d.cpu_visible(at) && cpu_shows_vram(d, d.bar1 + at, at);
}

bool fb_vram_find(Device& d, volatile uint8_t* cpu, uint64_t bytes, uint64_t& vram) {
    const uint64_t last = (bytes - 4) & ~3ull;
    auto shows = [&](uint64_t at) { return cpu_shows_vram(d, cpu, at) && cpu_shows_vram(d, cpu + last, at + last); };
    if (vram + bytes <= d.bar1_size && shows(vram)) return true;
    for (uint64_t at = 0; at + bytes <= d.bar1_size; at += 1u << 20) {
        if (at != vram && shows(at)) {
            vram = at;
            return true;
        }
    }
    return false;
}

bool vm_init(Device& d) {
    const Mmio& m = d.mmio;
    if (d.chip->igp) {
        d.stolen = static_cast<uint64_t>(m.rd(0x100e10)) << 12;
        d.vram_size = static_cast<uint64_t>(m.rd(0x100e14)) << 12;
    } else {
        const uint64_t r = m.rd(0x10020c);
        d.vram_size = (r & 0xff) << 32 | (r & 0xffffff00);
    }
    if (d.vram_size < (32ull << 20)) return d.fail("vm: vram size probe failed");
    if (!d.bar3_size) return d.fail("vm: no BAR3");
    d.bar1_size &= ~(kPage - 1);

    // nv50_ram_ctor / mcp77_ram_new keep the last MiB (VBIOS, IGP poller page) untouched.
    const uint64_t vram_end = d.vram_size - (1ull << 20) - (d.chip->igp ? 0x1000 : 0);
    const uint64_t cpu_top = d.bar1_size < vram_end ? d.bar1_size : vram_end & ~(kPage - 1);
    // The GPU pool takes VRAM above BAR1, or the top of BAR1 when all of VRAM is CPU visible.
    const bool gpu_in_bar1 = vram_end < cpu_top + kGpuPoolMin;
    if (cpu_top < kCpuPoolSize + (gpu_in_bar1 ? kGpuPoolMin : 0) + (16ull << 20))
        return d.fail("vm: bar1 window too small");
    const uint64_t cpu_lo = cpu_top - kCpuPoolSize;
    uint64_t gpu_lo = cpu_top, gpu_hi = vram_end;
    if (gpu_in_bar1) gpu_lo = cpu_lo - kGpuPoolMin, gpu_hi = cpu_lo;
    if (!d.cpu_heap.init(cpu_lo, kCpuPoolSize) || !d.gpu_heap.init(gpu_lo, gpu_hi - gpu_lo))
        return d.fail("vm: heap");
    d.vm_end = vram_end;
    d.base.vram_bytes = (gpu_lo < cpu_lo ? gpu_lo : cpu_lo) > d.scanout_vram
                            ? (gpu_lo < cpu_lo ? gpu_lo : cpu_lo) - d.scanout_vram
                            : 0;

    d.vm = gpu::make<Vm>();
    if (!d.vm) return d.fail("vm: out of memory");
    // Until the BAR1 VM is ours, VRAM goes through PRAMIN unless BAR1 is already linear.
    const uint64_t bar1_size = d.bar1_size;
    if (!bar1_linear(d, d.scanout_vram) || !bar1_linear(d, cpu_top - 4)) d.bar1_size = 0;

    // nv50_bar_oneinit(): BAR instance block with the page directory at pd_offset and the BAR1 DMA object.
    d.bar_mem = d.alloc(d.gpu_heap, kBarMemSize, 0x1000);
    if (!d.bar_mem) return d.fail("vm: no vram for the bar instance");
    d.vfill(d.bar_mem);
    if (!map_linear(d, d.vm->bar, 0, 0, bar1_size)) return d.fail("vm: bar1 page tables");
    join(d, d.vm->bar, d.bar_mem.vram);
    // BAR2 (PCI BAR3) gets its DMA object as in nouveau but no mappings: the driver never accesses it.
    ctxdma(d, d.bar_mem.vram + kBar2Obj, kBar2Base, kBar2Base + d.bar3_size - 1);
    ctxdma(d, d.bar_mem.vram + kBar1Obj, 0, bar1_size - 1);

    // Channel VM: all usable VRAM linear at kVmBase; joined into each channel instance block.
    if (!map_linear(d, d.vm->gpu, kVmBase, 0, vram_end)) return d.fail("vm: gpu page tables");
    if (!map_linear(d, d.vm->gpu, kVmZetaBase, 0, vram_end, kKindZ24S8) || !map_linear(d, d.vm->gpu, kVmZ32Base, 0, vram_end, kKindZ32) ||
        !map_linear(d, d.vm->gpu, kVmZ32S8Base, 0, vram_end, kKindZ32S8) ||
        !map_linear(d, d.vm->gpu, kVmColorBase, 0, vram_end, kKindBlockLinear) ||
        !map_linear(d, d.vm->gpu, kVmColor128Base, 0, vram_end, kKindBlockLinear128))
        return d.fail("vm: block-linear page tables");

    // nv50_bar_bar2_init / bar1_init / init. BAR2 (PCI BAR3) is not used and stays disabled.
    d.bar_flush();
    m.wr(0x001704, static_cast<uint32_t>(d.bar_mem.vram >> 12));
    m.wr(0x001704, 0x40000000 | static_cast<uint32_t>(d.bar_mem.vram >> 12));
    m.wr(0x00170c, 0x80000000 | kBar2Obj >> 4);
    m.wr(0x001708, 0x80000000 | kBar1Obj >> 4);
    for (uint32_t i = 0; i < 8; ++i) m.wr(0x001900 + i * 4, 0);
    vm_flush(d, 0x06);
    d.bar1_size = bar1_size;
    if (!bar1_linear(d, d.scanout_vram) || !bar1_linear(d, cpu_top - 4)) return d.fail("vm: bar1 not linear");
    return true;
}

} // namespace fb::nvt
