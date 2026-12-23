// amd-r300: probe and core glue
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "r300_internal.h"
#include "drivers/common/amd_fw.h"

namespace fb::r300 {

R300Dev g_r300{};

// --- Chipset Classification ---
// Families (Linux include/drm/drm_pciids.h), vertex shader engines and HyperZ RAM (Mesa r300_chipset.c:44-130), CP microcode
// (Linux r100.c:1042-1078)
namespace {
constexpr R300Chip kChips[] = {
    {"amd-r300", R300Family::kR300, R300Gen::kR300, 4, 10240, 4096, "R300"},   {"amd-r350", R300Family::kR350, R300Gen::kR300, 4, 10240, 4096, "R300"},
    {"amd-rv350", R300Family::kRV350, R300Gen::kR300, 2, 0, 5120, "R300"},     {"amd-rv380", R300Family::kRV380, R300Gen::kR300, 2, 10240, 5120, "R300"},
    {"amd-rs480", R300Family::kRS480, R300Gen::kR300, 0, 0, 5120, "R300"},     {"amd-r420", R300Family::kR420, R300Gen::kR400, 6, 10240, 4096, "R420"},
    {"amd-r423", R300Family::kR423, R300Gen::kR400, 6, 10240, 4096, "R420"},   {"amd-rv410", R300Family::kRV410, R300Gen::kR400, 6, 10240, 4096, "R420"},
    {"amd-rv515", R300Family::kRV515, R300Gen::kR500, 2, 10240, 4096, "R520"}, {"amd-r520", R300Family::kR520, R300Gen::kR500, 8, 10240, 4096, "R520"},
    {"amd-rv530", R300Family::kRV530, R300Gen::kR500, 5, 15360, 4096, "R520"}, {"amd-rv560", R300Family::kRV560, R300Gen::kR500, 8, 15360, 4096, "R520"},
    {"amd-rv570", R300Family::kRV570, R300Gen::kR500, 8, 15360, 4096, "R520"}, {"amd-r580", R300Family::kR580, R300Gen::kR500, 8, 15360, 4096, "R520"},
};
} // namespace

const R300Chip& r300_chip_of(R300Family f) { return kChips[static_cast<uint32_t>(f)]; }

const R300Chip& r300_chip(uint16_t dev_id) {
    switch (dev_id) {
    case 0x4144u: case 0x4145u: case 0x4146u: case 0x4147u: case 0x4E44u: case 0x4E45u: case 0x4E46u: case 0x4E47u:
        return r300_chip_of(R300Family::kR300);
    case 0x4148u: case 0x4E48u: case 0x4E49u: case 0x4E4Au: case 0x4E4Bu:
        return r300_chip_of(R300Family::kR350);
    case 0x4150u: case 0x4151u: case 0x4152u: case 0x4153u: case 0x4E50u: case 0x4E54u:
        return r300_chip_of(R300Family::kRV350);
    case 0x3E50u: case 0x5460u: case 0x5B60u: case 0x5B62u: case 0x5B63u:
        return r300_chip_of(R300Family::kRV380);
    case 0x4A48u: case 0x4A49u: case 0x4A4Au: case 0x4A4Bu: case 0x4A4Cu: case 0x4A50u:
        return r300_chip_of(R300Family::kR420);
    case 0x5548u: case 0x5549u: case 0x554Au: case 0x554Bu: case 0x554Du: case 0x554Fu: case 0x5D4Du: case 0x5D4Fu: case 0x5D52u:
        return r300_chip_of(R300Family::kR423);
    case 0x5653u: case 0x5E4Bu: case 0x5E4Cu: case 0x5E4Du:
        return r300_chip_of(R300Family::kRV410);
    case 0x5954u: case 0x5974u:
        return r300_chip_of(R300Family::kRS480);
    case 0x7142u: case 0x7146u: case 0x7147u: case 0x7149u: case 0x7183u:
        return r300_chip_of(R300Family::kRV515);
    case 0x7100u: case 0x7109u: case 0x710Au:
        return r300_chip_of(R300Family::kR520);
    case 0x71C0u: case 0x71C2u: case 0x71C5u: case 0x71C6u:
        return r300_chip_of(R300Family::kRV530);
    case 0x7291u:
        return r300_chip_of(R300Family::kRV560);
    case 0x7280u: case 0x7288u:
        return r300_chip_of(R300Family::kRV570);
    case 0x7240u: case 0x7244u: case 0x7249u: case 0x724Bu:
        return r300_chip_of(R300Family::kR580);
    default:
        return r300_chip_of(R300Family::kR300);
    }
}

// --- FIFO, Cache Flush, CP PM4 Ring & IRQ Fence ---
void r300_wait_fifo(R300Dev* d, uint32_t entries) {
    for (uint32_t spin = 0; spin < 200000u; ++spin) {
        if ((r32(d, kRegRbbmStatus) & kRbbmFifoMask) >= entries) return;
    }
}

void r300_flush_caches_mmio(R300Dev* d) {
    w32(d, kRegRb2dDstCacheCtl, kDstCacheFlushAll);
    for (uint32_t spin = 0; spin < 10000u; ++spin) {
        if ((r32(d, kRegRb2dDstCacheCtl) & kDstCacheBusy) == 0u) break;
    }
    w32(d, kRegRb3dDstCacheCtlstat, kDstCacheFlushAll);
    for (uint32_t spin = 0; spin < 10000u; ++spin) {
        if ((r32(d, kRegRb3dDstCacheCtlstat) & kDstCacheBusy) == 0u) break;
    }
    w32(d, kRegZbZcacheCtlstat, kZCacheFlushAll);
}

// The read pointer comes from the register: RB_NO_UPDATE keeps the CP from writing memory without a GART mapping
bool r300_cp_flush(R300Dev* d) {
    if (!d->cp_enabled || d->cp_pending == 0u) return true;
    const bool use_irq = (d->irq_claimed && d->ring != nullptr);

    if (use_irq) {
        r300_cp_push(d, pm4_type0(kRegGenIntStatus, 1u));
        r300_cp_push(d, kGenIntSwFire);
    }

    r300_mb();
    w32(d, kRegCpRbWptr, d->cp_wptr);

    const uint32_t fast_spins = use_irq ? 64u : 200000u;
    for (uint32_t spin = 0; spin < fast_spins; ++spin) {
        if ((r32(d, kRegCpRbRptr) & kRingMaskDw) == d->cp_wptr) {
            if (use_irq && (r32(d, kRegGenIntStatus) & kGenIntSwTest) != 0u) {
                w32(d, kRegGenIntStatus, kGenIntSwTest);
            }
            d->cp_pending = 0u;
            return true;
        }
    }

    if (use_irq) {
        for (uint32_t tries = 0; tries < 20u; ++tries) {
            (void)usr::ring_call(*d->ring, usr::make_sqe(abi::OpCode::kIrqWait, d->irq, 0, 0, 50u, 144));
            if ((r32(d, kRegGenIntStatus) & kGenIntSwTest) != 0u) {
                w32(d, kRegGenIntStatus, kGenIntSwTest);
            }
            if ((r32(d, kRegCpRbRptr) & kRingMaskDw) == d->cp_wptr) {
                d->cp_pending = 0u;
                return true;
            }
        }
    }

    r300_engine_reset(d);
    return false;
}

void r300_cp_reserve(R300Dev* d, uint32_t dwords) {
    if (!d->cp_enabled) return;
    if (d->cp_pending + dwords + 32u >= kRingDwords) {
        (void)r300_cp_flush(d);
    }
}

void r300_emit_reg(R300Dev* d, uintptr_t reg, uint32_t val) {
    if (!d->cp_enabled) {
        r300_wait_fifo(d, 1u);
        w32(d, reg, val);
        return;
    }
    r300_cp_reserve(d, 2u);
    if (!d->cp_enabled) {
        r300_wait_fifo(d, 1u);
        w32(d, reg, val);
        return;
    }
    r300_cp_push(d, pm4_type0(static_cast<uint32_t>(reg), 1u));
    r300_cp_push(d, val);
}

void r300_emit_reg_seq(R300Dev* d, uintptr_t reg, const uint32_t* vals, uint32_t count) {
    if (count == 0u) return;
    if (!d->cp_enabled) {
        for (uint32_t i = 0; i < count; ++i) {
            r300_wait_fifo(d, 1u);
            w32(d, reg + i * 4u, vals[i]);
        }
        return;
    }
    r300_cp_reserve(d, count + 1u);
    if (!d->cp_enabled) {
        for (uint32_t i = 0; i < count; ++i) {
            r300_wait_fifo(d, 1u);
            w32(d, reg + i * 4u, vals[i]);
        }
        return;
    }
    r300_cp_push(d, pm4_type0(static_cast<uint32_t>(reg), count));
    for (uint32_t i = 0; i < count; ++i) r300_cp_push(d, vals[i]);
}

// Microcode pairs of big-endian words (Linux r100.c:1124-1144)
bool r300_cp_load(R300Dev* d, const uint8_t* fw, size_t len) {
    if (!fw || len < 8u || (len & 7u)) return false;
    r300_wait_idle_mmio(d);
    w32(d, kRegCpMeRamAddr, 0u);
    for (size_t i = 0; i < len; i += 8u) {
        w32(d, kRegCpMeRamDataH, abi::rd_be32(fw + i));
        w32(d, kRegCpMeRamDataL, abi::rd_be32(fw + i + 4u));
    }
    d->cp_ucode_loaded = true;
    return true;
}

// Ring in the reserved VRAM tail (Linux r100.c:1146-1245)
void r300_cp_init(R300Dev* d) {
    if (!d->cp_ucode_loaded || d->ring_va == 0) {
        d->cp_enabled = false;
        return;
    }
    auto* rb = reinterpret_cast<volatile uint32_t*>(d->ring_va);
    for (uint32_t i = 0; i < kRingDwords; ++i) rb[i] = abi::cpu_to_le32(pm4_type2());
    r300_mb();

    d->cp_wptr = 0u;
    d->cp_pending = 0u;

    const uint32_t cntl = kRbBufSz | kRbBlkSz | kRbMaxFetch | kRbNoUpdate;
    w32(d, kRegCpRbWptrDelay, 64u);
    w32(d, kRegCpRbCntl, cntl);
    w32(d, kRegCpRbBase, d->mc_fb_base + d->ring_vram_off);
    w32(d, kRegCpRbCntl, cntl | kRbRptrWrEna);
    w32(d, kRegCpRbRptrWr, 0u);
    w32(d, kRegCpRbWptr, 0u);
    w32(d, kRegCpRbCntl, cntl);
    w32(d, kRegCpCsqMode, 80u | 16u << 8);
    w32(d, kRegCpRbWptrDelay, 0u);
    w32(d, kRegCpCsqMode, 0x4d4du);
    d->cp_csq_cntl = kCsqPribmIndbm;
    w32(d, kRegCpCsqCntl, d->cp_csq_cntl);

    if (d->irq_claimed) {
        w32(d, kRegGenIntStatus, kGenIntSwTest);
        w32(d, kRegGenIntCntl, kGenIntSwEn);
    }
    d->cp_enabled = true;
}

// Raster pipes and their tiles (Linux r300.c:362-400, r420.c:90-160)
void r300_gpu_init(R300Dev* d) {
    const R300Family f = d->chip->family;
    if (d->gen == R300Gen::kR300) {
        d->gb_pipes = (f == R300Family::kR300 && d->device_id != 0x4144u) || (f == R300Family::kR350 && d->device_id != 0x4148u) ? 2u : 1u;
    } else {
        w32(d, kRegGaEnhance, 0xfu);
        r300_wait_idle_mmio(d);
        d->gb_pipes = ((r32(d, kRegGbPipeSelect) >> 12) & 3u) + 1u;
        if (d->device_id == 0x5e4cu || d->device_id == 0x5e4fu) d->gb_pipes = 1u;
        w32(d, kRegSuRegDest, (1u << d->gb_pipes) - 1u);
    }
    d->z_pipes = f == R300Family::kRV530 ? ((r32(d, kRegRv530GbPipeSelect2) & 3u) == 3u ? 2u : 1u) : d->gb_pipes;
    constexpr uint32_t kPipeField[5] = {0, 0, 3, 6, 7};
    d->tile_config = kTileEnable | kTileSize16 | kTileSubpixel16 | kPipeField[d->gb_pipes < 5u ? d->gb_pipes : 4u] << 1;
    w32(d, kRegGbTileConfig, d->tile_config);
    r300_wait_idle_mmio(d);
    w32(d, kRegDstPipeConfig, r32(d, kRegDstPipeConfig) | kPipeAutoConfig);
    w32(d, kRegRb2dDstCacheMode, r32(d, kRegRb2dDstCacheMode) | kDcAutoflush | kDcDisableIgnorePe);
}

// Engine state before the first 3D work (Linux r300.c:246-338)
void r300_ring_start(R300Dev* d) {
    r300_emit_reg(d, kRegIsyncCntl, kIsyncAnyIdle2d | kIsyncAnyIdle3d | kIsyncWaitIdleGui | kIsyncCpscratchIdleGui);
    r300_emit_reg(d, kRegGbTileConfig, d->tile_config);
    r300_emit_reg(d, kRegWaitUntil, kWaitUntil2dIdleClean | kWaitUntil3dIdleClean);
    r300_emit_reg(d, kRegDstPipeConfig, kPipeAutoConfig);
    r300_emit_reg(d, kRegGbSelect, 0u);
    r300_emit_reg(d, kRegGbEnable, 0u);
    if (d->is_r500) {
        r300_emit_reg(d, kRegSuRegDest, (1u << d->gb_pipes) - 1u);
        r300_emit_reg(d, kRegVapIndexOffset, 0u);
    }
    r300_emit_reg(d, kRegRb3dDstCacheCtlstat, kDcFlushFree);
    r300_emit_reg(d, kRegZbZcacheCtlstat, kZcFlushFree);
    r300_emit_reg(d, kRegWaitUntil, kWaitUntil2dIdleClean | kWaitUntil3dIdleClean);
    r300_emit_reg(d, kRegGbAaConfig, 0u);
    r300_emit_reg(d, kRegRb3dDstCacheCtlstat, kDcFlushFree);
    r300_emit_reg(d, kRegZbZcacheCtlstat, kZcFlushFree);
    r300_emit_reg(d, kRegGbMsPos0, kMsPosCentre0);
    r300_emit_reg(d, kRegGbMsPos1, kMsPosCentre1);
    r300_emit_reg(d, kRegGaEnhance, kGaDeadlockCntl | kGaFastsync);
    r300_emit_reg(d, kRegGaPolyMode, 0u);
    r300_emit_reg(d, kRegGaRoundMode, kGaRoundNearest);
    (void)r300_cp_flush(d);
}

void r300_engine_reset(R300Dev* d) {
    w32(d, kRegGenIntCntl, 0u);
    r300_flush_caches_mmio(d);

    const uint32_t orig = r32(d, kRegRbbmSoftReset);
    w32(d, kRegRbbmSoftReset, orig | kSoftResetEngineMask);
    (void)r32(d, kRegRbbmSoftReset);
    spin_delay(2000u);
    w32(d, kRegRbbmSoftReset, orig & ~kSoftResetEngineMask);
    (void)r32(d, kRegRbbmSoftReset);
    spin_delay(2000u);

    w32(d, kRegGenIntStatus, 0xFFFFFFFFu);

    d->cp_wptr = 0u;
    d->cp_pending = 0u;
    d->cp_3d_dirty = false;
    d->cp_2d_dirty = false;

    ++d->cp_reset_count;
    if (d->cp_reset_count > 3u || !d->cp_ucode_loaded) {
        d->cp_enabled = false;
    } else if (d->cp_enabled) {
        r300_cp_init(d);
    }
    r300_init_2d(d);
}

void r300_wait_idle_mmio(R300Dev* d) {
    r300_wait_fifo(d, 64u);
    bool idle = false;
    for (uint32_t spin = 0; spin < 400000u; ++spin) {
        if ((r32(d, kRegRbbmStatus) & kRbbmGuiActive) == 0u) {
            idle = true;
            break;
        }
    }
    if (!idle) {
        r300_engine_reset(d);
        return;
    }
    r300_flush_caches_mmio(d);
}

void r300_sync_3d_to_2d(R300Dev* d) {
    if (d->cp_3d_dirty) {
        d->cp_3d_dirty = false;
        r300_emit_reg(d, kRegWaitUntil, 1u << 17); // WAIT_3D_IDLECLEAN
        r300_emit_reg(d, kRegRb3dDstCacheCtlstat, kDstCacheFlushAll);
        r300_emit_reg(d, kRegZbZcacheCtlstat, kZCacheFlushAll);
    }
}

void r300_sync_2d_to_3d(R300Dev* d) {
    if (d->cp_2d_dirty) {
        d->cp_2d_dirty = false;
        r300_emit_reg(d, kRegWaitUntil, 1u << 16); // WAIT_2D_IDLECLEAN
        r300_emit_reg(d, kRegRb2dDstCacheCtl, kDstCacheFlushAll);
    }
}

// Idle engines, caches written back and no old data in the read buffer of the host data path (Linux r100.c:858-865)
void r300_hw_wait_idle(FbDev* self) {
    auto* d = reinterpret_cast<R300Dev*>(self);
    r300_sync_3d_to_2d(d);
    if (d->cp_enabled && d->cp_pending > 0u) {
        (void)r300_cp_flush(d);
    }
    r300_wait_idle_mmio(d);
    const uint32_t hdp = r32(d, kRegHostPathCntl);
    w32(d, kRegHostPathCntl, hdp | kHdpReadInvalidate);
    w32(d, kRegHostPathCntl, hdp & ~kHdpReadInvalidate);
}

} // namespace fb::r300

namespace fb {
using namespace r300;

FbDev* probe_amd_r300_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    // BAR0 = VRAM aperture, BAR2 = MMIO registers.
    if (abi::pci_bar_va(pinfo, 0) == 0 || abi::pci_bar_va(pinfo, 2) == 0) return nullptr;

    R300Dev& d = g_r300;
    d = R300Dev{};
    d.mmio      = abi::pci_bar_va(pinfo, 2);
    d.ring      = &ring;
    d.device_id = pinfo.device;
    d.irq       = pinfo.irq;

    d.chip    = &r300_chip(pinfo.device);
    d.gen     = d.chip->gen;
    d.is_r500 = (d.gen == R300Gen::kR500);
    const char* name = d.chip->name;

    // Read GPU MC VRAM base address (fallback to BAR0)
    uint32_t fb_loc = 0u;
    if (d.is_r500) {
        w32(&d, kRegMcIndIndex, 0x04u); // R520/RV515 MC_FB_LOCATION
        fb_loc = r32(&d, kRegMcIndData);
    } else {
        fb_loc = r32(&d, kRegMcFbLocation);
    }
    if (fb_loc != 0u && fb_loc != 0xFFFFFFFFu) {
        d.mc_fb_base = (fb_loc & 0xFFFFu) << 16;
    } else {
        d.mc_fb_base = static_cast<uint32_t>(pinfo.bar[0].addr);
    }

    constexpr size_t kMappedVramBytes = 32u * 1024u * 1024u;
    const size_t avail_vram = (pinfo.bar[0].map_size < kMappedVramBytes)
                                  ? static_cast<size_t>(pinfo.bar[0].map_size)
                                  : kMappedVramBytes;
    if (avail_vram <= kTailReserveBytes) return nullptr;

    const uint32_t tail_base = static_cast<uint32_t>(avail_vram - kTailReserveBytes);
    const uintptr_t vram_va  = abi::pci_bar_va(pinfo, 0);

    d.base.name        = name;
    d.base.hw_present  = true;
    d.base.hw_2d_accel = true;
    d.base.hw_3d_accel = false; // set once the CP runs
    d.base.hw_cursor   = true;
    d.base.pixels      = reinterpret_cast<volatile uint32_t*>(vram_va);
    d.base.vram_bytes  = tail_base;

    d.ring_vram_off   = tail_base + kRingOffRel;
    d.ring_va         = vram_va + d.ring_vram_off;
    d.cursor_vram_off = tail_base + kCursorOffRel;
    d.cursor_va       = vram_va + d.cursor_vram_off;

    // Wire all FbDev hooks
    d.base.hw_fill_rect            = r300_hw_fill_rect;
    d.base.hw_blit_2d              = r300_hw_blit_2d;
    d.base.hw_blit_mono1bpp        = r300_hw_blit_mono1bpp;
    d.base.hw_set_mode             = r300_hw_set_mode;
    d.base.hw_set_scanout          = r300_hw_set_scanout;
    d.base.hw_wait_idle            = r300_hw_wait_idle;
    d.base.hw_cursor_set           = r300_hw_cursor_set;
    d.base.hw_cursor_move          = r300_hw_cursor_move;

    if (pinfo.irq != 0u) {
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, pinfo.irq, 0, 0, 0, 142)) == 0) {
            d.irq_claimed = true;
        }
    }

    r300_init_2d(&d);
    {
        amd::FirmwareReader reader(ring);
        uint8_t* fw = nullptr;
        size_t fw_len = 0;
        bool legacy = false;
        if (reader.load(d.chip->fw, "cp", &fw, &fw_len, &legacy)) {
            (void)r300_cp_load(&d, fw, fw_len);
            usr::free(fw);
        }
    }
    r300_gpu_init(&d);
    r300_cp_init(&d);
    if (d.cp_enabled) {
        r300_ring_start(&d);
        d.base.hw_3d_accel = r300_init_pipe(&d);
    }
    (void)r300_probe_edid(&d);

    // Adopt active BIOS VBE / UEFI GOP 32bpp mode if already configured
    abi::FbBootInfo binfo{};
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                           reinterpret_cast<uintptr_t>(&binfo),
                                           sizeof(binfo), 6, 111)) == 0 &&
        binfo.present && binfo.width > 0 && binfo.height > 0 && binfo.bpp == 32u) {
        d.base.width    = binfo.width;
        d.base.height   = binfo.height;
        d.base.pitch    = binfo.pitch;
        d.base.bpp      = binfo.bpp;
        d.base.fb_bytes = static_cast<size_t>(binfo.pitch) * binfo.height;
        return &d.base;
    }

    uint32_t mode_w = 1024u, mode_h = 768u;
    if (d.edid.valid) {
        d.base.edid_data = d.edid.raw;
        d.base.edid_len  = sizeof(d.edid.raw);
        edid_pick_supported_mode(d.edid, &mode_w, &mode_h);
    }
    if (!r300_hw_set_mode(&d.base, mode_w, mode_h, 32u)) return nullptr;
    return &d.base;
}

} // namespace fb
