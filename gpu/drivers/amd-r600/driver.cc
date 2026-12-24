// AMD R600/R700: probe, firmware and hooks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "r600_internal.h"
#include "drivers/common/amd_fw.h"
#include "common/cmdline.h"

namespace fb::r600 {

R600Dev g_r600{};

bool r600_set_pll(R600Dev* d, uint32_t dotclk_khz) {
    // Reference clock = 27000 kHz; VCO = 27000 * fb_div / ref_div, dotclk = VCO / post_div
    uint32_t best_err = 0xFFFFFFFFu;
    uint32_t best_ref = 3u, best_fb = 80u, best_post = 10u;
    for (uint32_t ref = 2u; ref <= 12u; ++ref) {
        for (uint32_t post = 2u; post <= 32u; ++post) {
            const uint32_t vco = dotclk_khz * post;
            if (vco < 600000u || vco > 1200000u) continue;
            const uint32_t fb = (vco * ref + 13500u) / 27000u;
            if (fb < 16u || fb > 255u) continue;
            const uint32_t clk = (27000u * fb) / (ref * post);
            const uint32_t err = (clk > dotclk_khz) ? (clk - dotclk_khz) : (dotclk_khz - clk);
            if (err < best_err) {
                best_err = err;
                best_ref = ref;
                best_fb = fb;
                best_post = post;
            }
        }
    }
    if (best_err == 0xFFFFFFFFu) return false;

    w32(d, kRegP1PllRefDiv, best_ref);
    w32(d, kRegP1PllFbDiv, best_fb << 16);
    w32(d, kRegP1PllPostDiv, best_post);
    w32(d, kRegP1PllCntl, r32(d, kRegP1PllCntl) | 1u);
    spin_delay(10000u);
    return true;
}

// Graphics init, microcode, ring and the engine's shaders; 2D stays with the CPU when one fails
bool start(R600Dev* d, const uint8_t* pfp, size_t pfp_bytes, const uint8_t* me, size_t me_bytes) {
    FbDev& b = d->base;
    b.hw_2d_accel = false;
    if (!gpu_init(d) || !cp_start(d, pfp, pfp_bytes, me, me_bytes) || !engine_init(d)) return false;
    b.hw_2d_accel = true;
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d, b.hw_blit_mono1bpp = hw_blit_mono1bpp;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area;
    b.hw_wait_idle = wait_idle, b.hw_fence = hw_fence, b.hw_fence_passed = hw_fence_passed;
    init_pipe(d);
    return true;
}

namespace {

uint64_t clock_now(R600Dev* d) { return usr::clock_us(*d->io); }

void load_and_start(R600Dev* d) {
    amd::FirmwareReader reader(*d->io);
    uint8_t *pfp = nullptr, *me = nullptr;
    size_t pfp_len = 0, me_len = 0;
    bool legacy;
    const char* fw = fw_name(d->family);
    if (!reader.load(fw, "pfp", &pfp, &pfp_len, &legacy) || !reader.load(fw, "me", &me, &me_len, &legacy))
        d->state = "no-firmware";
    else if (start(d, pfp, pfp_len, me, me_len))
        init_prog(d); // the programmable level; the host rig keeps the fixed one of start()
    if (pfp) usr::free(pfp);
    if (me) usr::free(me);
}

} // namespace

} // namespace fb::r600

namespace fb {
using namespace r600;

FbDev* probe_amd_r600_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    // BAR0 = VRAM aperture, BAR2 = MMIO registers.
    if (abi::pci_bar_va(pinfo, 0) == 0 || abi::pci_bar_va(pinfo, 2) == 0) return nullptr;

    R600Dev& d = g_r600;
    d = R600Dev{};
    d.mmio = abi::pci_bar_va(pinfo, 2);
    d.io = &ring;
    d.clock_us = clock_now;
    d.device_id = pinfo.device;
    if (!family_of(pinfo.device, d.family)) return nullptr;

    // GPU address of VRAM from MC_VM_FB_LOCATION (FB_BASE in 16 MiB units, low half)
    const uint32_t fb_loc = r32(&d, is_r700(d.family) ? reg::kR700McVmFbLocation : reg::kR600McVmFbLocation);
    if (fb_loc == 0u || fb_loc == 0xFFFFFFFFu) return nullptr;
    d.vram_mc_base = static_cast<uint64_t>(fb_loc & 0xFFFFu) << 24;

    // The aperture as far as VRAM reaches (CONFIG_MEMSIZE), the driver's own memory at its top
    uint64_t mapped = pinfo.bar[0].map_size;
    const uint32_t memsize = r32(&d, reg::kConfigMemsize);
    if (memsize && memsize < mapped) mapped = memsize;
    if (mapped < (16u << 20)) return nullptr;
    d.area = static_cast<uint32_t>((mapped - kAreaBytes) & ~uint64_t{0xffff});
    d.vram = reinterpret_cast<volatile uint8_t*>(abi::pci_bar_va(pinfo, 0));

    d.base.name = chip_name(d.family);
    d.base.hw_present = true;
    d.base.hw_cursor = true;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(d.vram);
    d.base.vram_bytes = d.area;
    d.cursor_vram_off = d.area + kAreaCursor;
    d.cursor_va = reinterpret_cast<uintptr_t>(d.vram + d.cursor_vram_off);
    d.zs_direct = usr::cmdline_has(ring, "r600.zs_direct=1");
    d.base.hw_set_mode = r600_hw_set_mode;
    d.base.hw_set_scanout = r600_hw_set_scanout;
    d.base.hw_cursor_set = r600_hw_cursor_set;
    d.base.hw_cursor_move = r600_hw_cursor_move;

    load_and_start(&d);

    // Adopt active BIOS VBE / UEFI GOP 32bpp mode if already configured
    abi::FbBootInfo binfo{};
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&binfo), sizeof(binfo),
                                           6, 111)) == 0 &&
        binfo.present && binfo.width > 0 && binfo.height > 0 && binfo.bpp == 32u) {
        d.base.width = binfo.width;
        d.base.height = binfo.height;
        d.base.pitch = binfo.pitch;
        d.base.bpp = binfo.bpp;
        d.base.fb_bytes = static_cast<size_t>(binfo.pitch) * binfo.height;
        return &d.base;
    }

    if (!r600_hw_set_mode(&d.base, 1024u, 768u, 32u)) return nullptr;
    return &d.base;
}

} // namespace fb
