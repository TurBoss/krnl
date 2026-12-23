// NVIDIA GF100 memory setup: VRAM sizing, LTC, BAR1 identity window and the shared GPU VM
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "nvf.h"
#include "drivers/nv-common/vm_gf100.h"

namespace fb::nvf {
namespace {

using namespace nv::gf100;

bool init_ltc(Device& d, uint32_t ltc_nr) {
    const Mmio& m = d.mmio;
    const uint32_t tag_base = ltc_tag_ram(d, ltc_nr);
    if (!tag_base) return d.fail("ltc: no vram for tags");

    // 128 KiB big pages; the LTC setting must agree with the MMU one.
    m.mask(0x100c80, 1, 0);
    m.mask(0x17e820, 0x00100000, 0);
    m.wr(0x17e8d8, ltc_nr);
    m.wr(0x17e8d4, tag_base);
    m.mask(0x17e8c0, 2, 2);
    return true;
}

} // namespace

void vm_flush(Device& d) {
    d.bar_flush();
    (void)invalidate(d.mmio, d.vm_pd, 0x1);
    (void)invalidate(d.mmio, d.bar_pd, 0x5);
}

bool vm_init(Device& d) {
    const Mmio& m = d.mmio;
    const Vram v = probe_vram(m, false); // uniform lower region only
    d.vram_size = v.lower;
    if (d.vram_size < (64ull << 20)) return d.fail("vm: vram size probe failed");
    d.bar1_size &= ~(kBigPage - 1);
    if (d.bar1_size < 2 * kCpuPoolSize || d.bar1_size + (64ull << 20) > d.vram_size)
        return d.fail("vm: bar1 window size");
    if (!bar1_is_linear(d)) return d.fail("vm: bar1 not linear after post");

    const uint64_t vram_end = d.vram_size - (1ull << 20);
    if (!d.cpu_heap.init(d.bar1_size - kCpuPoolSize, kCpuPoolSize) ||
        !d.gpu_heap.init(d.bar1_size, vram_end - d.bar1_size))
        return d.fail("vm: heap");
    if (!init_ltc(d, v.ltc_nr)) return false;

    d.bar_inst = d.alloc(d.gpu_heap, 0x1000);
    d.bar_pd = d.alloc(d.gpu_heap, kPdSize);
    d.vm_pd = d.alloc(d.gpu_heap, kPdSize);
    if (!d.bar_inst || !d.bar_pd || !d.vm_pd) return d.fail("vm: no vram for page tables");
    d.vfill(d.bar_inst);
    d.vfill(d.bar_pd);
    d.vfill(d.vm_pd);

    // BAR1 VA X == VRAM X keeps the firmware console mapping valid once the BAR1 VM is on.
    if (!map_big(d, d.bar_pd, 0, 0, d.bar1_size, kKindPitch)) return d.fail("vm: bar1 page tables");
    join(d, d.bar_inst, d.bar_pd, d.bar1_size);

    if (!map_big(d, d.vm_pd, kVmBase, 0, vram_end, kKindPitch) ||
        !map_big(d, d.vm_pd, kVmBlBase, 0, d.bar1_size, kKindBlColor) ||
        !map_big(d, d.vm_pd, kVmZ16Base, 0, d.bar1_size, kKindZ16) ||
        !map_big(d, d.vm_pd, kVmZ24Base, 0, d.bar1_size, kKindZ24S8) ||
        !map_big(d, d.vm_pd, kVmZ32FBase, 0, d.bar1_size, kKindZ32F) ||
        !map_big(d, d.vm_pd, kVmZ32S8Base, 0, d.bar1_size, kKindZ32S8))
        return d.fail("vm: gpu page tables");

    d.bar_flush();
    m.wr(0x1704, 0x80000000 | static_cast<uint32_t>(d.bar_inst.vram >> 12));
    d.bar_flush();
    d.bar_flush();
    vm_flush(d);
    return true;
}

} // namespace fb::nvf
