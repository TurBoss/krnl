// Matrox M9x (M9120/M9128/M9140/M9148/M9188, PCI 102b:0540): PCI probe & FbDev glue
// Ported from René Rebe's Linux DRM & Mesa M9x drivers (git-m9x).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/matrox-m9x/m9x_internal.h"

namespace fb::m9x {

M9xDev g_m9x{};

namespace {

uintptr_t m9x_dma_va_base() {
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    return driver_fixed_va(0x00000010002C0000ULL);
#else
    return driver_fixed_va(0x102C0000U);
#endif
}

bool alloc_dma_pool(abi::IoRing& ring, M9xDev& d) {
    const uint32_t total = kCmdRingBytes + kFencePageBytes;
    uint64_t dma_pa = 0;
    const uintptr_t va = m9x_dma_va_base();
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, va, total, 0, 520);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&dma_pa);
    if (usr::ring_call(ring, sqe) != 0 || dma_pa == 0 || dma_pa + total > 0x100000000ULL) {
        return false;
    }
    const uint32_t pa = static_cast<uint32_t>(dma_pa);
    d.cmd_cpu   = reinterpret_cast<uint32_t*>(va);
    d.cmd_bus   = pa;
    d.fence_cpu = reinterpret_cast<volatile uint32_t*>(va + kCmdRingBytes);
    d.fence_bus = pa + kCmdRingBytes;
    return true;
}

} // namespace

} // namespace fb::m9x

namespace fb {

FbDev* probe_matrox_m9x_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    using namespace m9x;
    if (pinfo.device != abi::kPciDevMatroxM9x) return nullptr;

    // BAR0 is 64-bit VRAM on M9x, so MMIO moves to BAR2 (fallback to BAR1 if non-empty).
    const uint32_t mmio_bar = pinfo.bar[1].size ? 1u : 2u;
    if (pinfo.bar[0].va == 0 || pinfo.bar[0].size < (8ULL << 20) ||
        pinfo.bar[mmio_bar].va == 0 || pinfo.bar[mmio_bar].size < 0x2000u) {
        return nullptr;
    }

    M9xDev& d = g_m9x;
    d = M9xDev{};
    d.ring = &ring;
    d.mmio = static_cast<uintptr_t>(pinfo.bar[mmio_bar].va);

    // BAR0 [0, 224M) is the identity VRAM view; [224M, 256M) is the surface window.
    size_t vram = static_cast<size_t>(pinfo.bar[0].size);
    if (vram > kMaxCpuVramBytes) vram = kMaxCpuVramBytes;

    // Reserve top of identity VRAM for restore pool, cursor, 2D scratch, 3D transient streams, record buf, and sys arena.
    const size_t reserved = ((kRestoreBytes + kCursorBytes + kFillScratchBytes +
                              kTransientBytes + kRecordBytes + kSysArenaBytes + 0x2FFFFu) & ~size_t(0xFFFFu));
    if (vram <= reserved + (4ULL << 20)) return nullptr;
    const uint32_t rsv_base = static_cast<uint32_t>(vram - reserved);
    d.restore_vram   = rsv_base;
    d.cursor_vram    = (rsv_base + kRestoreBytes + 0xFFFu) & ~0xFFFu;
    d.fill_src_vram  = (d.cursor_vram + kCursorBytes + 0xFFFu) & ~0xFFFu;
    d.transient_vram = (d.fill_src_vram + kFillScratchBytes + 0xFFFu) & ~0xFFFu;
    d.record_vram    = (d.transient_vram + kTransientBytes + 0xFFFu) & ~0xFFFu;
    d.sys_vram       = (d.record_vram + kRecordBytes + 0xFFFu) & ~0xFFFu;

    d.base.name = "matrox-m9x";
    d.base.hw_present = true;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(pinfo.bar[0].va));
    d.base.vram_bytes = rsv_base;
    d.base.depths = kDepth32;
    d.base.scanout_align = 4096u;
    d.base.hw_depth24 = true;
    d.base.hw_dual_tex = true;
    d.base.hw_cursor = true;

    const bool dma_ok = alloc_dma_pool(ring, d);

    display_init(d);

    if (dma_ok && engine_init(d)) {
        d.base.hw_2d_accel = true;
        d.base.hw_3d_accel = true;
        d.base.hw_fill_rect = hw_fill_rect;
        d.base.hw_blit_2d = hw_blit_2d;
        d.base.hw_fill_area = hw_fill_area;
        d.base.hw_copy_area = hw_copy_area;
        d.base.hw_flush = hw_flush;
        d.base.hw_wait_idle = hw_wait_idle;
        d.base.hw_fence = hw_fence;
        d.base.hw_fence_passed = hw_fence_passed;
        d.base.pipe_caps = pipe_caps;
        d.base.pipe_clear = pipe_clear;
        d.base.pipe_shader_create = pipe_shader_create;
        d.base.pipe_shader_destroy = pipe_shader_destroy;
        d.base.pipe_draw_supported = pipe_draw_supported;
        d.base.pipe_draw = pipe_draw;
        d.base.draw_tris = draw_tris;
        d.base.tnl_coord_min = -2048.0f;
        d.base.tnl_coord_max = 4096.0f;
    }

    d.base.hw_set_mode = hw_set_mode;
    d.base.hw_set_scanout = hw_set_scanout;
    d.base.hw_cursor_set = hw_cursor_set;
    d.base.hw_cursor_move = hw_cursor_move;

    if (pinfo.fb_boot_width >= 320u && pinfo.fb_boot_height >= 200u) {
        d.base.width = pinfo.fb_boot_width;
        d.base.height = pinfo.fb_boot_height;
        d.base.pitch = pinfo.fb_boot_pitch;
        d.base.set_depth(32u);
        d.base.fb_bytes = static_cast<size_t>(d.base.pitch) * d.base.height;
    } else {
        (void)hw_set_mode(&d.base, 1024u, 768u, 32u);
    }

    usr::KlogLine(ring).s("[m9x] matrox-m9x vram=").u(static_cast<uint32_t>(d.base.vram_bytes >> 20))
        .s("MiB mmio=BAR").u(mmio_bar)
        .s(d.base.hw_3d_accel ? " 2D+3D+cursor" : " KMS+cursor");
    return &d.base;
}

} // namespace fb
