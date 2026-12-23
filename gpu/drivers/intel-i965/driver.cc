// intel-i965: probe and core glue
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "i965_internal.h"

namespace fb::i965 {

I965Dev g_i965{};


uint32_t i965_gtt_count_valid_pages(const I965Dev* d, uint32_t max_pages) {
    if (!d || !d->gtt_enabled || d->gtt_va == 0 || d->gtt_max_entries == 0u) return 0u;
    const uint32_t limit = (max_pages < d->gtt_max_entries) ? max_pages : d->gtt_max_entries;
    uint32_t valid = 0u;
    for (uint32_t p = 0; p < limit; ++p) {
        const uint32_t pte = mmio_r32(d->gtt_va, static_cast<uintptr_t>(p) * 4u);
        if ((pte & kGttPteValid) == 0u) break;
        ++valid;
    }
    return valid;
}

const char* i965_chip_name(uint16_t dev_id, I965Gen* out_gen) {
    switch (dev_id) {
        case abi::kPciDevIntelI946GZ:
        case abi::kPciDevIntelQ965:
            *out_gen = I965Gen::kGen4;
            return "intel-gma3000";
        case abi::kPciDevIntelG35:
            *out_gen = I965Gen::kGen4;
            return "intel-x3500";
        case abi::kPciDevIntelG965:
            *out_gen = I965Gen::kGen4;
            return "intel-x3000";
        case abi::kPciDevIntelGM965:
        case abi::kPciDevIntelGME965:
            *out_gen = I965Gen::kGen4;
            return "intel-x3100";
        case abi::kPciDevIntelGM45:
        case abi::kPciDevIntelEgl:
        case abi::kPciDevIntelQ45:
        case abi::kPciDevIntelG45:
        case abi::kPciDevIntelG41:
        case abi::kPciDevIntelB43:
        case abi::kPciDevIntelB43Rev:
            *out_gen = I965Gen::kGen45;
            return "intel-x4500";
        default:
            *out_gen = I965Gen::kGen4;
            return "intel-i965";
    }
}

bool i965_ring_init(I965Dev* d) {
    if (d->dma_va == 0 || d->dma_pa == 0 || d->ring_va == 0) return false;

    w32(d, kRegPrb0Ctl, 0u);
    w32(d, kRegMiMode, kMiModeMaskStopRing | kMiModeStopRing);
    for (uint32_t i = 0; i < 100000u; ++i) {
        if ((r32(d, kRegMiMode) & kMiModeIdle) != 0u) break;
    }

    auto* ring_mem = reinterpret_cast<volatile uint32_t*>(d->ring_va);
    for (uint32_t i = 0; i < kRingDwords; ++i) ring_mem[i] = kMiNoop;
    auto* hws = reinterpret_cast<volatile uint32_t*>(d->dma_va + kHwsOffset);
    for (uint32_t i = 0; i < 1024u; ++i) hws[i] = 0u;

    w32(d, kRegHwsPga, d->dma_pa + kHwsOffset);
    w32(d, kRegHwstam, ~kIrqUserInterrupt);
    w32(d, kRegIir, 0xFFFFFFFFu);
    w32(d, kRegImr, ~kIrqUserInterrupt);
    w32(d, kRegIer, kIrqUserInterrupt);

    w32(d, kRegPrb0Head, 0u);
    w32(d, kRegPrb0Tail, 0u);
    w32(d, kRegPrb0Start, d->ring_gtt_off);
    w32(d, kRegPrb0Ctl, (kRingBytes - 4096u) | kPrb0CtlValid);
    w32(d, kRegMiMode, kMiModeMaskStopRing); // Resume ring
    mmio_flush(d);

    d->ring_tail = 0u;
    d->fence_seq = 0u;
    d->ring_ready = true;
    return true;
}

void i965_ring_reset(I965Dev* d) {
    ++d->ring_reset_count;
    (void)i965_ring_init(d);
}

bool i965_ring_wait_space(I965Dev* d, uint32_t dwords) {
    if (!d->ring_ready) return false;
    const uint32_t need_bytes = (dwords + 4u) * 4u;
    for (uint32_t spin = 0; spin < 2000000u; ++spin) {
        const uint32_t head = r32(d, kRegPrb0Head) & 0x001FFFFCu;
        const uint32_t free_bytes = ((head - d->ring_tail - 8u) & kRingMask);
        if (free_bytes >= need_bytes) return true;
        asm volatile("" ::: "memory");
    }
    i965_ring_reset(d);
    return d->ring_ready;
}

void i965_wait_idle(FbDev* self) {
    auto* d = reinterpret_cast<I965Dev*>(self);
    if (!d->ring_ready) return;

    const uint32_t seq = ++d->fence_seq;
    if (!i965_ring_wait_space(d, 10u)) return;
    i965_ring_emit(d, kCmdPipeControl);
    i965_ring_emit(d, (1u << 12) | (1u << 11) | (1u << 10) | (1u << 0)); // WC|IS|TC|DC flush
    i965_ring_emit(d, 0u);
    i965_ring_emit(d, 0u);
    i965_ring_emit(d, kMiFlush);
    i965_ring_emit(d, kMiStoreDataIndex);
    i965_ring_emit(d, kHwsFenceIdx << 2);
    i965_ring_emit(d, seq);
    i965_ring_emit(d, kMiUserInterrupt);
    i965_ring_commit(d);

    auto* hws = reinterpret_cast<volatile uint32_t*>(d->dma_va + kHwsOffset);
    for (uint32_t spin = 0; spin < 2000000u; ++spin) {
        if (hws[kHwsFenceIdx] >= seq) {
            w32(d, kRegIir, kIrqUserInterrupt);
            return;
        }
        if (d->irq_claimed && spin == 4096u && d->ring) {
            (void)usr::ring_call(*d->ring, usr::make_sqe(abi::OpCode::kIrqWait, d->irq, 0, 0, 2, 141));
        }
        asm volatile("" ::: "memory");
    }
    i965_ring_reset(d);
}

// --- KMS Modesetting (Pipe A / DPLL A / ADPA CRT / LVDS / SDVO / Plane A) ---
bool i965_calc_dpll(I965Gen gen, uint32_t target_khz, bool lvds, uint32_t* out_fp, uint32_t* out_dpll) {
    // Refclk = 96 MHz. Gen4 VCO = 1400..2800 MHz, Gen4.5 (G4X) VCO = 1750..3500 MHz.
    const uint32_t vco_min = (gen == I965Gen::kGen45) ? 1750000u : 1400000u;
    const uint32_t vco_max = (gen == I965Gen::kGen45) ? 3500000u : 2800000u;
    const uint32_t p2 = (target_khz < 200000u) ? 10u : 5u;

    uint32_t best_err = 0xFFFFFFFFu;
    uint32_t best_n = 3u, best_m1 = 17u, best_m2 = 7u, best_p1 = 2u;

    for (uint32_t n = 1u; n <= 4u; ++n) {
        for (uint32_t m1 = 10u; m1 <= 22u; ++m1) {
            for (uint32_t m2 = 5u; m2 <= 9u; ++m2) {
                const uint32_t m = 5u * (m1 + 2u) + (m2 + 2u);
                if (m < 70u || m > 120u) continue;
                const uint32_t vco = (96000u * m) / (n + 2u);
                if (vco < vco_min || vco > vco_max) continue;
                for (uint32_t p1 = 1u; p1 <= 8u; ++p1) {
                    const uint32_t clk = vco / (p1 * p2);
                    const uint32_t err = (clk > target_khz) ? (clk - target_khz) : (target_khz - clk);
                    if (err < best_err) {
                        best_err = err;
                        best_n = n;
                        best_m1 = m1;
                        best_m2 = m2;
                        best_p1 = p1;
                    }
                }
            }
        }
    }
    if (best_err == 0xFFFFFFFFu) return false;

    *out_fp = ((best_n & 0x3Fu) << 16) | ((best_m1 & 0x3Fu) << 8) | (best_m2 & 0x3Fu);
    const uint32_t p2_bits = (p2 == 5u) ? (1u << 24) : 0u;
    const uint32_t dpll_mode = lvds ? kDpllModeLvds : kDpllModeDacSerial;
    *out_dpll = kDpllVcoEnable | kDpllVgaModeDis | dpll_mode |
                p2_bits | (1u << (16u + best_p1 - 1u)) | (6u << 9); // DAC/Serial/LVDS 6x phase
    return true;
}

} // namespace fb::i965

namespace fb {
using namespace i965;

FbDev* probe_intel_i965_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    // BAR0 = GTTMMADR (MMIO + GTT), BAR2 = GMADR graphics aperture.
    if (abi::pci_bar_va(pinfo, 0) == 0 || abi::pci_bar_va(pinfo, 2) == 0) return nullptr;

    I965Dev& d = g_i965;
    d = I965Dev{};
    d.mmio = abi::pci_bar_va(pinfo, 0);
    d.ring = &ring;
    d.device_id = pinfo.device;
    d.irq = pinfo.irq;

    const char* name = i965_chip_name(pinfo.device, &d.gen);

    constexpr size_t kDefaultVramBytes = 32u * 1024u * 1024u;

    // Verify GTT enable status via PGETBL_CTL and clamp usable VRAM if readable GTT has <32 MiB valid.
    d.gtt_enabled = (r32(&d, kRegPgetblCtl) & kPgetblEnabled) != 0u;
    const uintptr_t gtt_off = (d.gen == I965Gen::kGen45) ? kGttMmioOffGen45 : kGttMmioOffGen4;
    {
        const uintptr_t mapped_bar0 = static_cast<uintptr_t>(pinfo.bar[0].map_size);
        if (mapped_bar0 > gtt_off) {
            d.gtt_va = d.mmio + gtt_off;
            d.gtt_max_entries = static_cast<uint32_t>((mapped_bar0 - gtt_off) / 4u);
        }
    }
    size_t total_vram_bytes = kDefaultVramBytes;
    if (pinfo.bar[2].map_size < total_vram_bytes) total_vram_bytes = static_cast<size_t>(pinfo.bar[2].map_size);
    if (total_vram_bytes <= kTailReserveBytes) return nullptr;
    if (d.gtt_enabled && d.gtt_va != 0) {
        const uint32_t max_pages = static_cast<uint32_t>(kDefaultVramBytes / 4096u);
        d.gtt_valid_pages = i965_gtt_count_valid_pages(&d, max_pages);
        if (d.gtt_valid_pages > 0u) {
            const size_t gtt_bytes = static_cast<size_t>(d.gtt_valid_pages) * 4096u;
            if (gtt_bytes < total_vram_bytes && gtt_bytes > kTailReserveBytes) {
                total_vram_bytes = gtt_bytes;
            }
        }
    }

    // Record BIOS-active LVDS / SDVO / HDMI outputs.
    d.lvds_active  = (r32(&d, kRegLvds) & kLvdsPortEn) != 0u;
    d.sdvob_active = (r32(&d, kRegSdvob) & (kSdvoEnable | kSdvoDetected)) != 0u;
    d.sdvoc_active = (r32(&d, kRegSdvoc) & (kSdvoEnable | kSdvoDetected)) != 0u;

    const uint32_t tail_base = static_cast<uint32_t>(total_vram_bytes - kTailReserveBytes);
    const uintptr_t gmadr_va = abi::pci_bar_va(pinfo, 2);

    d.base.name        = name;
    d.base.hw_present  = true;
    d.base.hw_2d_accel = true;
    d.base.hw_cursor   = true;
    d.base.pixels      = reinterpret_cast<volatile uint32_t*>(gmadr_va);
    d.base.vram_bytes  = tail_base;

    d.ring_gtt_off   = tail_base + kRingOffRel;
    d.ring_va        = gmadr_va + d.ring_gtt_off;
    d.cursor_gtt_off = tail_base + kCursorOffRel;

    d.base.hw_fill_rect            = i965_hw_fill_rect;
    d.base.hw_blit_2d              = i965_hw_blit_2d;
    d.base.hw_blit_mono1bpp        = i965_hw_blit_mono1bpp;
    d.base.hw_set_mode             = i965_hw_set_mode;
    d.base.hw_set_scanout          = i965_hw_set_scanout;
    d.base.hw_wait_idle            = i965_wait_idle;
    d.base.hw_cursor_set           = i965_hw_cursor_set;
    d.base.hw_cursor_move          = i965_hw_cursor_move;

    if (pinfo.irq != 0u) {
        if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, pinfo.irq, 0, 0, 0, 143)) == 0) {
            d.irq_claimed = true;
        }
    }

    uint64_t dma_pa = 0, dma_va = 0;
    abi::Sqe dma_sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, kDmaTotalBytes, 0, 142);
    dma_sqe.aux[0] = reinterpret_cast<uintptr_t>(&dma_pa);
    dma_sqe.aux[1] = reinterpret_cast<uintptr_t>(&dma_va);
    if (usr::ring_call(ring, dma_sqe) == 0 && dma_pa != 0 && dma_va != 0 && dma_pa + kDmaTotalBytes <= 0x100000000ULL) {
        d.dma_va = static_cast<uintptr_t>(dma_va);
        d.dma_pa = static_cast<uint32_t>(dma_pa);
        (void)i965_ring_init(&d);
    }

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

    // Probe monitor EDID over I2C DDC (GPIOA CRT / GPIOB LVDS/DVI) and pick initial mode.
    static EdidModeInfo s_i965_edid{};
    s_i965_edid = EdidModeInfo{};
    const bool got_edid = d.lvds_active
        ? (i965_probe_edid_gpio(&d, kRegGpioB, &s_i965_edid) || i965_probe_edid_gpio(&d, kRegGpioA, &s_i965_edid))
        : (i965_probe_edid_gpio(&d, kRegGpioA, &s_i965_edid) || i965_probe_edid_gpio(&d, kRegGpioB, &s_i965_edid));
    uint32_t init_w = 1024u, init_h = 768u;
    if (got_edid) {
        d.base.edid_data = s_i965_edid.raw;
        d.base.edid_len  = sizeof(s_i965_edid.raw);
        edid_pick_supported_mode(s_i965_edid, &init_w, &init_h);
    }
    if (!i965_hw_set_mode(&d.base, init_w, init_h, 32u)) {
        if ((init_w != 1024u || init_h != 768u) &&
            i965_hw_set_mode(&d.base, 1024u, 768u, 32u)) {
            return &d.base;
        }
        return nullptr;
    }
    return &d.base;
}

} // namespace fb
