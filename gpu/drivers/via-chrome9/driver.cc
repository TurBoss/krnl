// VIA Chrome9 HD (VX900, PCI 1106:7122): PCI probe & FbDev glue
// Ported from René Rebe's Linux DRM & Mesa Chrome9 drivers (git-chrome9).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/via-chrome9/chrome9_internal.h"

namespace fb::chrome9 {

Chrome9Dev g_chrome9{};

namespace {

bool alloc_dma_pool(abi::IoRing& ring, Chrome9Dev& d) {
    uint64_t dma_pa = 0, dma_va = 0;
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, kDmaPoolBytes, 0, 530);
    sqe.aux[0] = reinterpret_cast<uintptr_t>(&dma_pa);
    sqe.aux[1] = reinterpret_cast<uintptr_t>(&dma_va);
    if (usr::ring_call(ring, sqe) != 0 || dma_pa == 0 || dma_va == 0 ||
        dma_pa + kDmaPoolBytes > 0x100000000ULL) {
        return false;
    }
    const uintptr_t va = static_cast<uintptr_t>(dma_va);
    const uint32_t  pa = static_cast<uint32_t>(dma_pa);
    d.ring_cpu   = reinterpret_cast<uint32_t*>(va);
    d.ring_pa    = pa;
    d.scratch_pa = pa + kRingBytes;
    d.fence_cpu  = reinterpret_cast<volatile uint32_t*>(va + kRingBytes + kPageBytes);
    d.fence_pa   = pa + kRingBytes + kPageBytes;
    __builtin_memset(reinterpret_cast<void*>(va), 0, kDmaPoolBytes);
    return true;
}

} // namespace

} // namespace fb::chrome9

namespace fb {

FbDev* probe_via_chrome9_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    using namespace chrome9;
    if (pinfo.vendor != abi::kPciVendVia || pinfo.device != abi::kPciDevViaChrome9Vx900) {
        return nullptr;
    }

    // VX900 BAR layout: BAR1 = MMIO (>= 64 KiB for HDMI + VGA aliases), BAR2 = local VRAM (SL).
    const uintptr_t mmio_va = abi::pci_bar_va(pinfo, 1);
    const uintptr_t vram_va = abi::pci_bar_va(pinfo, 2);
    if (mmio_va == 0 || vram_va == 0 ||
        pinfo.bar[1].map_size < 0x10000u || pinfo.bar[2].map_size < (8ULL << 20)) {
        return nullptr;
    }

    Chrome9Dev& d = g_chrome9;
    d = Chrome9Dev{};
    d.ring      = &ring;
    d.mmio      = mmio_va;
    d.vram      = vram_va;
    d.vram_size = static_cast<size_t>(pinfo.bar[2].map_size);
    d.revision  = pinfo.rev;

    // Reserve top of local VRAM (SL): 64 KiB GART, 4 KiB query page, 2x16 KiB cursor,
    // 64 KiB depth-only scratch RT, 64 KiB general scratch.
    constexpr size_t kReserved = kGartSize + kPageBytes + 2u * kCursorBytes + 131072u;
    if (d.vram_size <= kReserved + (4ULL << 20)) return nullptr;
    const uint32_t rsv_base = static_cast<uint32_t>((d.vram_size - kReserved) & ~size_t(0xFFFFu));
    d.scratch_vram       = rsv_base;
    d.depth_only_rt_vram = rsv_base + 65536u;
    d.cursor_vram[0]     = d.depth_only_rt_vram + 65536u;
    d.cursor_vram[1]     = d.cursor_vram[0] + kCursorBytes;
    d.query_vram         = static_cast<uint32_t>((d.vram_size - kGartSize - kPageBytes) & ~size_t(0xFFFu));
    d.gart_vram          = static_cast<uint32_t>((d.vram_size - kGartSize) & ~size_t(0xFFFu));

    if (pinfo.irq != 0u) {
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, pinfo.irq, 0, 0, 0, 531)) == 0) {
            d.irq_line = pinfo.irq;
            d.irq_claimed = true;
        }
    }

    d.base.name          = "via-chrome9";
    d.base.hw_present    = true;
    d.base.pixels        = reinterpret_cast<volatile uint32_t*>(vram_va);
    d.base.vram_bytes    = rsv_base;
    d.base.depths        = kDepth32;
    d.base.scanout_align = 4096u;
    d.base.hw_depth24    = true;
    d.base.hw_dual_tex   = true;
    d.base.hw_cursor     = true;

    display_init(d);

    const bool dma_ok = alloc_dma_pool(ring, d);
    if (dma_ok && engine_init(d)) {
        d.base.hw_2d_accel         = true;
        d.base.hw_3d_accel         = true;
        d.base.hw_fill_rect        = hw_fill_rect;
        d.base.hw_blit_2d          = hw_blit_2d;
        d.base.hw_fill_area        = hw_fill_area;
        d.base.hw_copy_area        = hw_copy_area;
        d.base.hw_vram_clear       = hw_vram_clear;
        d.base.hw_flush            = hw_flush;
        d.base.hw_wait_idle        = hw_wait_idle;
        d.base.hw_fence            = hw_fence;
        d.base.hw_fence_passed     = hw_fence_passed;
        d.base.pipe_caps           = pipe_caps;
        d.base.pipe_clear          = pipe_clear;
        d.base.pipe_shader_create  = pipe_shader_create;
        d.base.pipe_shader_destroy = pipe_shader_destroy;
        d.base.pipe_draw_supported = pipe_draw_supported;
        d.base.pipe_draw           = pipe_draw;
        d.base.draw_tris           = draw_tris;
        d.base.pipe_query_create   = pipe_query_create;
        d.base.pipe_query_destroy  = pipe_query_destroy;
        d.base.pipe_query_begin    = pipe_query_begin;
        d.base.pipe_query_end      = pipe_query_end;
        d.base.pipe_query_result   = pipe_query_result;
        d.base.tnl_coord_min       = -2048.0f;
        d.base.tnl_coord_max       = 4096.0f;
    }

    d.base.hw_set_mode    = hw_set_mode;
    d.base.hw_set_scanout = hw_set_scanout;
    d.base.hw_cursor_set  = hw_cursor_set;
    d.base.hw_cursor_move = hw_cursor_move;

    // Adopt firmware VBE/GOP 32bpp mode if present; otherwise pick EDID preferred mode or 1024x768x32.
    abi::FbBootInfo binfo{};
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                           reinterpret_cast<uintptr_t>(&binfo),
                                           sizeof(binfo), 6, 111)) == 0 &&
        binfo.present && binfo.width >= 320u && binfo.height >= 200u && binfo.bpp == 32u) {
        d.base.width    = binfo.width;
        d.base.height   = binfo.height;
        d.base.pitch    = binfo.pitch;
        d.base.set_depth(32u);
        d.base.fb_bytes = static_cast<size_t>(binfo.pitch) * binfo.height;
        d.iga1_enabled  = true;
    } else {
        uint32_t mw = 1024u, mh = 768u;
        if (d.edid.valid) edid_pick_supported_mode(d.edid, &mw, &mh);
        if (!hw_set_mode(&d.base, mw, mh, 32u)) {
            (void)hw_set_mode(&d.base, 1024u, 768u, 32u);
        }
    }

    usr::KlogLine(ring).s("[chrome9] VX900 rev ").u(d.revision)
        .s(" vram=").u(static_cast<uint32_t>(d.base.vram_bytes >> 20)).s("MiB")
        .s(d.hdmi_present ? " HDMI" : " VGA/DVI")
        .s(d.base.hw_3d_accel ? " 2D+3D+cursor" : " KMS+cursor");
    return &d.base;
}

} // namespace fb
