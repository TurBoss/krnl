// Matrox Parhelia (Parhelia-512, Parhelia8x, Parhelia-LX, P690): PCI probe & FbDev glue
// Ported from René Rebe's Linux DRM & Mesa Parhelia drivers (git-parhelia).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/matrox-parhelia/parhelia_internal.h"

namespace fb::parhelia {

ParheliaDev g_parhelia{};

namespace {

const ChipInfo* find_chip(uint16_t device) {
    for (const auto& c : kChips) {
        if (c.device == device) return &c;
    }
    return nullptr;
}

uintptr_t parhelia_dma_va_base() {
#if __SIZEOF_POINTER__ == 8 && !defined(__sparc__)
    return driver_fixed_va(0x0000001000240000ULL);
#else
    return driver_fixed_va(0x10240000U);
#endif
}

bool alloc_dma_pool(abi::IoRing& ring, ParheliaDev& d) {
    const uint32_t total = kRingBytes + kSecBytes + kVtxBytes + kWbBytes;
    uint64_t dma_pa = 0;
    const uintptr_t va = parhelia_dma_va_base();
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, va, total, 0, 510);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&dma_pa);
    if (usr::ring_call(ring, sqe) != 0 || dma_pa == 0 || dma_pa + total > 0x100000000ULL) {
        return false;
    }
    const uint32_t pa = static_cast<uint32_t>(dma_pa);
    d.primary_cpu = reinterpret_cast<uint32_t*>(va);
    d.primary_bus = pa;
    d.sec_cpu     = reinterpret_cast<uint32_t*>(va + kRingBytes);
    d.sec_bus     = pa + kRingBytes;
    d.vtx_cpu     = reinterpret_cast<uint32_t*>(va + kRingBytes + kSecBytes);
    d.vtx_bus     = pa + kRingBytes + kSecBytes;
    d.wb_cpu      = reinterpret_cast<volatile uint32_t*>(va + kRingBytes + kSecBytes + kVtxBytes);
    d.wb_bus      = pa + kRingBytes + kSecBytes + kVtxBytes;
    return true;
}

} // namespace

} // namespace fb::parhelia

namespace fb {

FbDev* probe_matrox_parhelia_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    using namespace parhelia;
    const ChipInfo* chip = find_chip(pinfo.device);
    if (!chip) return nullptr;

    // BAR0 = VRAM aperture (64-bit on P690 so MMIO moves to BAR2; 32-bit on earlier parts -> BAR1).
    const uint32_t mmio_bar = pinfo.bar[1].size ? 1u : 2u;
    if (pinfo.bar[0].va == 0 || pinfo.bar[0].size == 0 ||
        pinfo.bar[mmio_bar].va == 0 || pinfo.bar[mmio_bar].size < 0x2000u) {
        return nullptr;
    }

    ParheliaDev& d = g_parhelia;
    d = ParheliaDev{};
    d.ring = &ring;
    d.chip = chip;
    d.pci_rev = pinfo.rev;
    d.mmio = static_cast<uintptr_t>(pinfo.bar[mmio_bar].va);

    d.base.name = chip->name;
    d.base.hw_present = true;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(pinfo.bar[0].va));
    const size_t total_vram = static_cast<size_t>(pinfo.bar[0].size);
    if (total_vram > kCursorBytes + 0x10000u) {
        d.cursor_vram = static_cast<uint32_t>((total_vram - kCursorBytes) & ~size_t(0xFFFu));
        d.base.vram_bytes = d.cursor_vram;
        d.base.hw_cursor = true;
    } else {
        d.base.vram_bytes = total_vram;
    }
    d.base.depths = kDepth16 | kDepth32;
    d.base.scanout_align = 4096u;
    d.base.hw_depth24 = true;
    d.base.hw_stencil = true;
    d.base.hw_dual_tex = true;

    // Allocate contiguous 32-bit DMA pool for ring, secondary command buffer, vertex buffer, and writeback page.
    const bool dma_ok = alloc_dma_pool(ring, d);

    display_init(d);

    if (dma_ok && engine_init(d)) {
        d.base.hw_2d_accel = true;
        d.base.hw_3d_accel = d.warp_ok;
        d.base.hw_fill_rect = hw_fill_rect;
        d.base.hw_blit_2d = hw_blit_2d;
        d.base.hw_fill_area = hw_fill_area;
        d.base.hw_copy_area = hw_copy_area;
        d.base.hw_flush = hw_flush;
        d.base.hw_wait_idle = hw_wait_idle;
        d.base.hw_fence = hw_fence;
        d.base.hw_fence_passed = hw_fence_passed;
        if (d.warp_ok) {
            d.base.pipe_caps = pipe_caps;
            d.base.pipe_clear = pipe_clear;
            d.base.pipe_shader_create = pipe_shader_create;
            d.base.pipe_shader_destroy = pipe_shader_destroy;
            d.base.pipe_draw_supported = pipe_draw_supported;
            d.base.pipe_draw = pipe_draw;
            d.base.hw_upload_tex = hw_upload_tex;
            d.base.draw_tris = draw_tris;
            d.base.tnl_coord_min = -2048.0f;
            d.base.tnl_coord_max = 4096.0f;
        }
    }

    d.base.hw_set_mode = hw_set_mode;
    d.base.hw_set_scanout = hw_set_scanout;
    if (d.cursor_vram) {
        d.base.hw_cursor_set = hw_cursor_set;
        d.base.hw_cursor_move = hw_cursor_move;
    }

    // Adopt boot framebuffer geometry if available, otherwise set 1024x768x32.
    if (pinfo.fb_boot_width >= 320u && pinfo.fb_boot_height >= 200u) {
        d.base.width = pinfo.fb_boot_width;
        d.base.height = pinfo.fb_boot_height;
        d.base.pitch = pinfo.fb_boot_pitch;
        d.base.set_depth(pinfo.fb_boot_bpp == 16u ? 16u : 32u);
        d.base.fb_bytes = static_cast<size_t>(d.base.pitch) * d.base.height;
    } else {
        (void)hw_set_mode(&d.base, 1024u, 768u, 32u);
    }

    usr::KlogLine(ring).s("[parhelia] ").s(chip->name)
        .s(" vram=").u(static_cast<uint32_t>(d.base.vram_bytes >> 20)).s("MiB")
        .s(" mmio=BAR").u(mmio_bar)
        .s(d.base.hw_3d_accel ? " 2D+3D(WARP)" : (d.base.hw_2d_accel ? " 2D" : " KMS-only"));
    return &d.base;
}

} // namespace fb
