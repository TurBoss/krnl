// ati-radeon: probe and core glue
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "radeon_internal.h"
#include "drivers/amd-common/legacy_3d_draw.h"
#include "drivers/common/legacy_3d.h"

namespace fb::radeon {

RadeonDev g_radeon{};

void radeon_invalidate_cache(RadeonDev* r) {
    r->reg_cache_valid = false;
    r->pipe_valid = r->pipe_stipple_valid = false;
    r->last_rb3d_cntl  = 0xFFFFFFFFu;
    r->last_blendcntl  = 0xFFFFFFFFu;
    r->last_zstencil   = 0xFFFFFFFFu;
    r->last_stencilref = 0xFFFFFFFFu;
    r->last_pp_cntl    = 0xFFFFFFFFu;
    r->last_pp_misc    = 0xFFFFFFFFu;
    r->last_pp_fog     = 0xFFFFFFFFu;
    r->last_se_cntl    = 0xFFFFFFFFu;
    r->last_dst_off    = 0xFFFFFFFFu;
    r->last_dst_pitch  = 0xFFFFFFFFu;
    r->last_z_off      = 0xFFFFFFFFu;
    r->last_z_pitch    = 0xFFFFFFFFu;
    r->last_re_tl      = 0xFFFFFFFFu;
    r->last_re_wh      = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < 2u; ++i) {
        r->last_txfilter[i] = 0xFFFFFFFFu;
        r->last_txformat[i] = 0xFFFFFFFFu;
        r->last_txoffset[i] = 0xFFFFFFFFu;
        r->last_txsize[i]   = 0xFFFFFFFFu;
        r->last_txpitch[i]  = 0xFFFFFFFFu;
        r->last_txcblend[i] = 0xFFFFFFFFu;
        r->last_txablend[i] = 0xFFFFFFFFu;
    }
}

RadeonChipset radeon_classify(uint16_t dev_id) {
    switch (dev_id) {
        case abi::kPciDevAtiR100Qd:
        case abi::kPciDevAtiR100Qe:
        case abi::kPciDevAtiR100Qf:
        case abi::kPciDevAtiR100Qg:
            return RadeonChipset::kR100;
        case abi::kPciDevAtiRv200:
            return RadeonChipset::kRv200;
        case abi::kPciDevAtiR200Bb:
        case abi::kPciDevAtiR200Qh:
        case abi::kPciDevAtiR200Ql:
        case abi::kPciDevAtiR200Qm:
            return RadeonChipset::kR200;
        case abi::kPciDevAtiRv250If:
        case abi::kPciDevAtiRv250Ig:
        case abi::kPciDevAtiM9Ld:
        case abi::kPciDevAtiM9Lf:
        case abi::kPciDevAtiM9Lg:
            return RadeonChipset::kRv250;
        case abi::kPciDevAtiRv2805960:
        case abi::kPciDevAtiRv2805961:
        case abi::kPciDevAtiRv2805962:
        case abi::kPciDevAtiRv2805964:
        case abi::kPciDevAtiRv2805965:
        case abi::kPciDevAtiM9p5c61:
        case abi::kPciDevAtiM9p5c63:
            return RadeonChipset::kRv280;
        case abi::kPciDevAtiRs3005834:
        case abi::kPciDevAtiRs3005835:
        case abi::kPciDevAtiRs3507834:
        case abi::kPciDevAtiRs3507835:
            return RadeonChipset::kRs300;
        default:
            return RadeonChipset::kRv100;
    }
}

const char* radeon_chip_name(RadeonChipset c) {
    switch (c) {
        case RadeonChipset::kR100:  return "ati-r100";
        case RadeonChipset::kRv200: return "ati-rv200";
        case RadeonChipset::kR200:  return "ati-r200";
        case RadeonChipset::kRv250: return "ati-rv250";
        case RadeonChipset::kRv280: return "ati-rv280";
        case RadeonChipset::kRs300: return "ati-rs300";
        default:                    return "ati-rv100";
    }
}


void radeon_wait_fifo(uintptr_t mmio, uint32_t entries) {
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        if ((r32(mmio, kRegRbbmStatus) & kRbbmFifoMask) >= entries) return;
    }
}

void radeon_flush_caches_mmio(uintptr_t mmio) {
    auto flush = [mmio](uintptr_t reg, uint32_t how) {
        w32(mmio, reg, how);
        for (uint32_t spin = 0; spin < 10000u && (r32(mmio, reg) & kDstCacheBusy); ++spin) {}
    };
    flush(kRegRb2dDstCacheCtl, kDstCacheFlushAll);
    flush(kRegRb3dDstCacheCtl, kDstCacheFlushAll);
    flush(kRegRb3dZCacheCtl, kZCacheFlushAll);
    const uint32_t hdp = r32(mmio, kRegHostPathCntl);
    w32(mmio, kRegHostPathCntl, hdp | kHdpReadInvalidate);
    w32(mmio, kRegHostPathCntl, hdp);
}

bool radeon_cp_flush(RadeonDev* r) {
    if (!r->cp_enabled || r->cp_pending == 0u) return true;
    const uintptr_t mmio = r->mmio;
    const bool use_irq = (r->irq_claimed && r->ring != nullptr);

    if (use_irq) {
        // Emit software-interrupt fence at the tail of the ring batch.
        radeon_cp_push_raw(r, pm4_type0(static_cast<uint32_t>(kRegGenIntStatus), 1u));
        radeon_cp_push_raw(r, kGenIntSwFire);
    }

    rad_mb();
    w32(mmio, kRegCpRbWptr, r->cp_wptr);

    auto* rptr_wb = reinterpret_cast<volatile uint32_t*>(r->cp_dma_va + kCpRingDwords * 4u);
    const uint32_t fast_spins = use_irq ? 64u : 200000u;
    for (uint32_t spin = 0; spin < fast_spins; ++spin) {
        rad_mb();
        const uint32_t cur = abi::le32_to_cpu(*rptr_wb) & (kCpRingDwords - 1u);
        if (cur == r->cp_wptr || (r32(mmio, kRegCpRbRptr) & (kCpRingDwords - 1u)) == r->cp_wptr) {
            if (use_irq && (r32(mmio, kRegGenIntStatus) & kGenIntSwTest) != 0u) {
                w32(mmio, kRegGenIntStatus, kGenIntSwTest);
            }
            r->cp_pending = 0u;
            return true;
        }
    }

    if (use_irq) {
        for (uint32_t tries = 0; tries < 20u; ++tries) {
            (void)usr::ring_call(*r->ring, usr::make_sqe(abi::OpCode::kIrqWait, r->irq, 0, 0, 50u, 134));
            const uint32_t istat = r32(mmio, kRegGenIntStatus);
            if ((istat & kGenIntSwTest) != 0u) {
                w32(mmio, kRegGenIntStatus, kGenIntSwTest);
            }
            rad_mb();
            const uint32_t cur = abi::le32_to_cpu(*rptr_wb) & (kCpRingDwords - 1u);
            if (cur == r->cp_wptr || (r32(mmio, kRegCpRbRptr) & (kCpRingDwords - 1u)) == r->cp_wptr) {
                r->cp_pending = 0u;
                return true;
            }
        }
    }

    // Ring timed out: soft-reset engine and recover cleanly.
    radeon_engine_reset(r);
    return false;
}

void radeon_cp_reserve(RadeonDev* r, uint32_t dwords) {
    if (!r->cp_enabled) return;
    if (r->cp_pending + dwords + 16u >= kCpRingDwords) {
        (void)radeon_cp_flush(r);
    }
}

void radeon_emit_reg(RadeonDev* r, uintptr_t reg, uint32_t val) {
    if (!r->cp_enabled) {
        radeon_wait_fifo(r->mmio, 1u);
        w32(r->mmio, reg, val);
        return;
    }
    radeon_cp_reserve(r, 2u);
    if (!r->cp_enabled) {
        radeon_wait_fifo(r->mmio, 1u);
        w32(r->mmio, reg, val);
        return;
    }
    radeon_cp_push_raw(r, pm4_type0(static_cast<uint32_t>(reg), 1u));
    radeon_cp_push_raw(r, val);
}

void radeon_engine_reset(RadeonDev* r) {
    const uintptr_t mmio = r->mmio;
    const uint32_t saved_csq = r->cp_csq_cntl ? r->cp_csq_cntl : r32(mmio, kRegCpCsqCntl);
    w32(mmio, kRegGenIntCntl, 0u);
    radeon_flush_caches_mmio(mmio);

    const uint32_t orig = r32(mmio, kRegRbbmSoftReset);
    w32(mmio, kRegRbbmSoftReset, orig | kSoftResetEngineMask);
    (void)r32(mmio, kRegRbbmSoftReset);
    for (uint32_t i = 0; i < 200u; ++i) (void)r32(mmio, kRegRbbmStatus);
    w32(mmio, kRegRbbmSoftReset, orig & ~kSoftResetEngineMask);
    (void)r32(mmio, kRegRbbmSoftReset);
    for (uint32_t i = 0; i < 200u; ++i) (void)r32(mmio, kRegRbbmStatus);

    w32(mmio, kRegGenIntStatus, 0xFFFFFFFFu);

    r->cp_wptr = 0u;
    r->cp_pending = 0u;
    r->cp_3d_dirty = false;
    radeon_invalidate_cache(r);
    ++r->cp_reset_count;
    if (r->cp_reset_count > 3u) {
        r->cp_enabled = false;
    }

    if (r->cp_enabled && r->cp_dma_pa != 0u) {
        auto* rptr_wb = reinterpret_cast<volatile uint32_t*>(r->cp_dma_va + kCpRingDwords * 4u);
        *rptr_wb = 0u;
        rad_mb();
        w32(mmio, kRegCpRbBase, r->cp_dma_pa);
        w32(mmio, kRegCpRbCntl, 10u); // log2(2048) - 1 = 10
        w32(mmio, kRegCpRbRptrAddr, r->cp_dma_pa + kCpRingDwords * 4u);
        w32(mmio, kRegCpRbWptr, 0u);
        if (saved_csq != 0u) {
            w32(mmio, kRegCpCsqCntl, saved_csq);
        }
        if (r->irq_claimed) {
            w32(mmio, kRegGenIntCntl, kGenIntSwEn);
        }
    }

    radeon_init_2d(r);
}

void radeon_wait_idle_mmio(RadeonDev* r) {
    const uintptr_t mmio = r->mmio;
    radeon_wait_fifo(mmio, 64u);
    bool idle = false;
    for (uint32_t spin = 0; spin < 400000u; ++spin) {
        if ((r32(mmio, kRegRbbmStatus) & kRbbmGuiActive) == 0u) {
            idle = true;
            break;
        }
    }
    if (!idle) {
        radeon_engine_reset(r);
        return;
    }
    radeon_flush_caches_mmio(mmio);
}

// Both engines idle with what they drew in memory, before anything queued after this
void radeon_sync_engines(RadeonDev* r) {
    r->cp_3d_dirty = false;
    radeon_emit_reg(r, kRegRb3dDstCacheCtl, kDstCacheFlushAll);
    radeon_emit_reg(r, kRegRb3dZCacheCtl, kZCacheFlushAll);
    radeon_emit_reg(r, kRegWaitUntil, kWait2dClean | kWait3dClean);
}

void radeon_cp_flush_3d(RadeonDev* r) {
    if (r->cp_3d_dirty) radeon_sync_engines(r);
}

void radeon_wait_idle(FbDev* self) {
    auto* r = reinterpret_cast<RadeonDev*>(self);
    radeon_cp_flush_3d(r);
    if (r->cp_enabled && r->cp_pending > 0u) {
        (void)radeon_cp_flush(r);
    }
    radeon_wait_idle_mmio(r);
}

void radeon_init_2d(RadeonDev* r) {
    const uintptr_t mmio = r->mmio;
    radeon_wait_fifo(mmio, 8u);
    w32(mmio, kRegDefaultScBottomR, (0x1FFFu << 16) | 0x1FFFu);
    w32(mmio, kRegScTopLeft, 0u);
    w32(mmio, kRegScBottomRight, (0x1FFFu << 16) | 0x1FFFu);
    w32(mmio, kRegDpWriteMask, 0xFFFFFFFFu);
    w32(mmio, kRegIsyncCntl, 0x0000001Fu); // Hardware 2D<->3D auto-sync
    // R200: SE_VAP_CNTL_STATUS and RE_CNTL, the TCL bypassed only on the IGP as in the X driver
    const bool vap = radeon_is_r200(r->chipset) && r->chipset != RadeonChipset::kRs300;
    w32(mmio, kRegSeCntlStatus, vap ? 0u : kSeTclBypass);
    w32(mmio, kRegSeCoordFmt, 0u);
    radeon_flush_caches_mmio(mmio);
    radeon_invalidate_cache(r);
}

// --- 2D Hardware Acceleration ---
// Pitches are in bytes and multiples of 64; the bits of planes are written
void radeon_fill(RadeonDev* r, uint32_t off, uint32_t pitch, uint32_t cpp, const pipe::Rect& to, uint32_t value, uint32_t planes) {
    if (!planes) return;
    radeon_cp_flush_3d(r);
    radeon_invalidate_cache(r);
    uint32_t x = to.x;
    radeon_emit_reg(r, kRegDpGuiMasterCntl, kGmcDstPitchOffCntl | (cpp == 2u ? kGmcDst16Bpp : kGmcDst32Bpp) | kGmcBrushSolidColor |
                                                kGmcRop3PatCopy | kGmcClrCmpCntlDis | kGmcAuxClipDis);
    radeon_emit_reg(r, kRegDstPitchOffset, radeon_pitch_offset(r, off, pitch, cpp, x));
    radeon_emit_reg(r, kRegDpWriteMask, planes);
    radeon_emit_reg(r, kRegDpBrushFrgdClr, value);
    radeon_emit_reg(r, kRegDpCntl, 3u); // DST_X_LEFT_TO_RIGHT | DST_Y_TOP_TO_BOTTOM
    radeon_emit_reg(r, kRegDstYX, to.y << 16 | x);
    radeon_emit_reg(r, kRegDstHeightWidth, to.h << 16 | to.w);
    if (planes != ~0u) radeon_emit_reg(r, kRegDpWriteMask, ~0u);
    if (!r->cp_enabled) radeon_wait_idle(&r->base);
}

namespace {
size_t r100_vram_bytes(const RadeonDev& r) {
    const uint32_t hw_mem = r32(r.mmio, kRegConfigMemSize);
    size_t vram = 32u * 1024u * 1024u;
    if (hw_mem >= 4u * 1024u * 1024u && hw_mem < vram) vram = hw_mem;
    return vram;
}

// Memory the CPU sees through BAR0 (as Linux r100_vram_init_sizes): the IGP's share of the north bridge from NB_TOM; the
// second aperture only on the RV280's second generation PCI interface, one otherwise (no multifunction check)
size_t r200_vram_bytes(const RadeonDev& r) {
    uint32_t mem = r32(r.mmio, kRegConfigMemSize);
    if (r.chipset == RadeonChipset::kRs300) {
        const uint32_t tom = r32(r.mmio, kRegNbTom);
        mem = ((tom >> 16) - (tom & 0xFFFFu) + 1u) << 16;
        w32(r.mmio, kRegConfigMemSize, mem);
    } else if (!mem) {
        mem = 8u * 1024u * 1024u;
        w32(r.mmio, kRegConfigMemSize, mem);
    }
    size_t aper = r32(r.mmio, kRegConfigAperSize);
    if (r.chipset == RadeonChipset::kRv280) {
        w32(r.mmio, kRegHostPathCntl, r32(r.mmio, kRegHostPathCntl) | kHdpAperCntl);
        aper *= 2u;
    }
    return aper && aper < mem ? aper : mem;
}
} // namespace

} // namespace fb::radeon

namespace fb {
using namespace radeon;

FbDev* probe_ati_radeon_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    // BAR0 = VRAM aperture, BAR2 = MMIO registers.
    if (abi::pci_bar_va(pinfo, 0) == 0 || abi::pci_bar_va(pinfo, 2) == 0) return nullptr;

    RadeonDev& r = g_radeon;
    r = RadeonDev{};
    r.ring = &ring;
    r.mmio = abi::pci_bar_va(pinfo, 2);
    r.device_id = pinfo.device;
    r.irq = pinfo.irq;
    r.chipset = radeon_classify(pinfo.device);

    // Read internal memory controller framebuffer base (MC_FB_LOCATION[15:0] << 16) & VRAM size (up to 32 MiB).
    const uint32_t mc_loc = r32(r.mmio, kRegMcFbLocation);
    r.mc_fb_base = (mc_loc & 0xFFFFu) << 16;
    size_t vram = radeon_is_r200(r.chipset) ? r200_vram_bytes(r) : r100_vram_bytes(r);
    if (pinfo.bar[0].map_size < vram) vram = static_cast<size_t>(pinfo.bar[0].map_size);

    r.base.name        = radeon_chip_name(r.chipset);
    r.base.hw_present  = true;
    r.base.hw_2d_accel = true;
    r.base.hw_3d_accel = true;
    r.base.hw_warp1    = true;
    r.base.hw_dual_tex = true;
    r.base.hw_tex16    = true;
    r.base.hw_stencil  = true;
    r.base.hw_cursor   = true;
    r.base.pixels      = reinterpret_cast<volatile uint32_t*>(abi::pci_bar_va(pinfo, 0));
    r.base.vram_bytes  = vram;

    r.base.hw_fill_rect          = radeon_hw_fill_rect;
    r.base.hw_blit_2d            = radeon_hw_blit_2d;
    r.base.hw_blit_mono1bpp      = radeon_hw_blit_mono1bpp;
    r.base.hw_set_mode           = radeon_hw_set_mode;
    r.base.hw_set_scanout        = radeon_hw_set_scanout;
    r.base.hw_wait_idle          = radeon_wait_idle;
    r.base.hw_clear_z16          = radeon_hw_clear_z16;
    r.base.hw_clear_z24s8        = radeon_hw_clear_z24s8;
    r.base.hw_cursor_set         = radeon_hw_cursor_set;
    r.base.hw_cursor_move        = radeon_hw_cursor_move;
    if (radeon_is_r200(r.chipset)) { // the pipe only: the R100 3D registers are not those of this engine
        r.base.hw_warp1 = r.base.hw_dual_tex = false;
        r200_init_pipe(r.base);
    } else { // the R100 3D registers: the old hooks and the pipe
        r.base.hw_draw_gouraud_tri   = radeon_hw_draw_gouraud_tri;
        r.base.hw_draw_tex_tri       = radeon_hw_draw_tex_tri;
        r.base.hw_draw_tex_tris      = radeon_hw_draw_tex_tris;
        r.base.hw_draw_tex_tris_f    = radeon_hw_draw_tex_tris_f;
        r.base.hw_draw_dual_tex_tris = radeon_hw_draw_dual_tex_tris;
        r.base.hw_draw_dual_tex_tris_f = radeon_hw_draw_dual_tex_tris_f;
        r.base.hw_set_3d_state       = amd_common::amd_set_3d_state<RadeonDev>;
        legacy_3d_bind_hooks<RadeonDev>(r.base);
        r.base.hw_set_tex_meta       = radeon_hw_set_tex_meta;
        radeon_init_pipe(r.base);
    }

    // Claim PCI IRQ for CP software-interrupt fence completion.
    if (pinfo.irq != 0u) {
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, pinfo.irq, 0, 0, 0, 133)) == 0) {
            r.irq_claimed = true;
        }
    }

    // Allocate 16 KiB contiguous <4 GiB DMA memory for the CP bus-mastering ring buffer.
    // Activates automatically if CP microcode is already running; otherwise uses MMIO FIFO.
    uint64_t dma_pa = 0, dma_va = 0;
    abi::Sqe dma_sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, 16384u, 0, 132);
    dma_sqe.aux[0] = reinterpret_cast<uintptr_t>(&dma_pa);
    dma_sqe.aux[1] = reinterpret_cast<uintptr_t>(&dma_va);
    if (usr::ring_call(ring, dma_sqe) == 0 && dma_pa != 0 && dma_va != 0 && dma_pa + 16384u <= 0x100000000ULL) {
        r.cp_dma_va = static_cast<uintptr_t>(dma_va);
        r.cp_dma_pa = static_cast<uint32_t>(dma_pa);
        auto* z = reinterpret_cast<uint8_t*>(r.cp_dma_va);
        for (size_t i = 0; i < 16384u; ++i) z[i] = 0;
        const uint32_t csq_cntl = r32(r.mmio, kRegCpCsqCntl);
        if ((csq_cntl & 0xF0000000u) != 0u) {
            r.cp_csq_cntl = csq_cntl;
            w32(r.mmio, kRegCpRbBase, r.cp_dma_pa);
            w32(r.mmio, kRegCpRbCntl, 10u); // log2(2048) - 1 = 10
            w32(r.mmio, kRegCpRbRptrAddr, r.cp_dma_pa + kCpRingDwords * 4u);
            w32(r.mmio, kRegCpRbWptr, 0u);
            r.cp_wptr = 0u;
            r.cp_pending = 0u;
            r.cp_enabled = true;
            if (r.irq_claimed) {
                w32(r.mmio, kRegGenIntStatus, kGenIntSwTest);
                w32(r.mmio, kRegGenIntCntl, kGenIntSwEn);
            }
            radeon_emit_reg(&r, kRegDpWriteMask, 0xFFFFFFFFu);
            (void)radeon_cp_flush(&r);
        }
    }

    // Probe monitor native resolution via I2C DDC2 / VESA EDID 1.3 (GPIO_VGA_DDC).
    uint32_t pref_w = 1024u, pref_h = 768u;
    static EdidModeInfo s_radeon_edid{};
    s_radeon_edid = EdidModeInfo{};
    if (radeon_probe_edid(r.mmio, &s_radeon_edid)) {
        r.base.edid_data = s_radeon_edid.raw;
        r.base.edid_len  = sizeof(s_radeon_edid.raw);
        r.edid_w = s_radeon_edid.width;
        r.edid_h = s_radeon_edid.height;
        edid_pick_supported_mode(s_radeon_edid, &pref_w, &pref_h);
    }

    // Adopt firmware/bootloader 32bpp mode if already active; otherwise natively modeset EDID/1024x768.
    abi::FbBootInfo binfo{};
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                           reinterpret_cast<uintptr_t>(&binfo),
                                           sizeof(binfo), 6, 111)) == 0 &&
        binfo.present && binfo.width > 0 && binfo.height > 0 && binfo.bpp == 32u) {
        r.base.width    = binfo.width;
        r.base.height   = binfo.height;
        r.base.pitch    = binfo.pitch;
        r.base.bpp      = binfo.bpp;
        r.base.fb_bytes = static_cast<size_t>(binfo.pitch) * binfo.height;
        radeon_init_2d(&r);
        return &r.base;
    }

    if (!radeon_hw_set_mode(&r.base, pref_w, pref_h, 32u)) return nullptr;
    return &r.base;
}

} // namespace fb
