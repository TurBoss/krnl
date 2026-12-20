// Read-only Evergreen power, thermal and hotplug state. Register definitions from
// Linux drivers/gpu/drm/radeon/evergreend.h and cypress_dpm.c.
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/fb_drv.h"
#include "display.h"
#include "edid.h"
#include "hotplug.h"
#include "shader_cache.h"
#include "texture_cache.h"

namespace fb::juniper {

struct Device : FbDev {
    abi::IoRing* io = nullptr;
    uintptr_t mmio = 0;
    uint64_t mmio_bytes = 0;
    uint8_t edid_raw[256]{};
    Edid sink{};
    Hotplug hdmi{};
    bool force_modes = false;
    uint64_t scanout_capacity = 0;
    uint64_t boot_offset = 0;
    volatile uint32_t* queue = nullptr;
    uint64_t mc = 0;
    uint32_t tail = 0, seq = 0, fills = 0, copies = 0;
    bool voltage = false;
    bool native_boot = false;
    const char* mode = nullptr;
    uint32_t mode_reg = 0, mode_value = 0;
    const char* power = nullptr;
    const char* graphics = nullptr;
    uint32_t cp_tail = 0, cp_seq = 0, covered = 0, errors = 0, sample = 0;
    ShaderCache* cache = nullptr;
    struct Batch {
        uint32_t words = 0, draws = 0, vertices = 0, textures = 0;
        TextureCache textures_cache{};
    } batch;
    uint32_t texture_hits = 0, batches = 0, max_batch = 0;
    uint32_t programs = 0, shaders = 0;
    uint32_t scaled = 0, draws = 0, clears = 0, sampled = 0, dual = 0, rejects = 0;
    bool tested = false;
};

inline void status(FbDev* fb, gpu::Vec<char>& out) {
    const auto& d = *static_cast<Device*>(fb);
    const auto base = d.mmio;
    auto read = [base](uintptr_t offset) {
        return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(base + offset));
    };
    auto field = [&](const char* name, uint32_t value) {
        char buf[16];
        const size_t n = usr::append_uint(buf, 0, value);
        (void)out.append(name, usr::cstr_len(name));
        (void)out.append(buf, n);
    };
    auto signed_field = [&](const char* name, int value) {
        char buf[16];
        size_t n = 0;
        const uint32_t mag = value < 0 ? (0u - static_cast<uint32_t>(value)) : static_cast<uint32_t>(value);
        if (value < 0) buf[n++] = '-';
        n = usr::append_uint(buf, n, mag);
        (void)out.append(name, usr::cstr_len(name));
        (void)out.append(buf, n);
    };

    // Match the eight-digit hexadecimal metrics in the Navi 23 ctl line.
    auto hex = [&](const char* name, uint32_t value) {
        (void)out.append(name, usr::cstr_len(name));
        for (int shift = 28; shift >= 0; shift -= 4)
            (void)out.push("0123456789abcdef"[(value >> shift) & 15u]);
    };
    // Only this board has a verified 27 MHz reference and known MPLL pairs.
    const bool known = d.mmio_bytes >= 0x4030 && read(0x4000) == 0x68ba1002 && read(0x402c) == 0x23121787;
    if (known) {
        const auto ad = read(0x624), dq = read(0x62c);
        unsigned mhz = 0;
        if (ad == 0x89d00030 && dq == 0x89d00030) mhz = 1200;
        if (ad == 0x85b20018 && dq == 0x05b20018) mhz = 300;
        if (mhz) {
            hex(" mem_mhz=", mhz);
            field(" mclk_mhz=", mhz);
        }
        // The thermal controller owns PWM. This is duty, not tachometer RPM.
        const auto thermal = read(0x730), scale = read(0x770) & 255;
        const unsigned duty = (thermal >> 9) & 255;
        if (scale == 135 && duty <= scale) {
            const unsigned pct = (100*duty + scale/2)/scale;
            hex(" fan_pwm_pct=", pct);
            field(" fan_pwm_est_pct=", pct);
        }
    }

    if (d.power) {
        (void)out.append(" smc=", 5);
        (void)out.append(d.power, usr::cstr_len(d.power));
        if (d.voltage) {
            field(" mc_bank=", (read(0x29f4) >> 16) & 1);
            const unsigned slot = (read(0x63c) >> 6) & 3;
            const auto pins = read(0x678+slot*4);
            constexpr unsigned mv[] = {950, 1000, 1100, 1200};
            field(" vddc_req_mv=", mv[((pins >> 15) & 1) | ((pins >> 18) & 2)]);
            field(" vddci_req_mv=", (pins & 0x40000) ? 1000 : 1100);
        }
        field(" smc_msg=", read(0x20c) & 65535);
    }
    if (d.queue) {
        field(" dma_fill=", d.fills);
        field(" dma_copy=", d.copies);
        field(" dma_seq=", d.seq);
        field(" dma_idle=", read(0xd034) & 1);
        field(" dma_rptr=", read(0xd008) & 0x3fffc);
        field(" dma_wptr=", read(0xd00c) & 0x3fffc);
    }
    if (d.graphics) {
        (void)out.append(" gfx=", 5);
        (void)out.append(d.graphics, usr::cstr_len(d.graphics));
        field(" gfx_seq=", d.cp_seq);
        field(" gfx_rptr=", read(0x8700) & 0xffff);
        field(" gfx_wptr=", read(0xc114) & 0xffff);
        field(" grbm_status_hi=", read(0x8010) >> 16); // flags, not the Navi 23 busy percentage
        field(" fixed=", d.draw_fixed != nullptr);
        if (d.pipe_draw && d.cache) {
            field(" shaders=", d.shaders);
            field(" programs=", d.programs);
            field(" batches=", d.batches);
            field(" texture_hits=", d.texture_hits);
            field(" max_batch=", d.max_batch);
            field(" cache_hits=", d.cache->hits);
            field(" cache_misses=", d.cache->misses);
        }
        field(" scaled=", d.scaled);
        field(" native=", d.draws);
        field(" clears=", d.clears);
        field(" sampled=", d.sampled);
        field(" dual=", d.dual);
        field(" rejects=", d.rejects);
        field(" covered=", d.covered);
        field(" errors=", d.errors);
        field(" sample=", d.sample & 0xffffff);
    }
    if (d.hw_poll_display) {
        field(" hdmi_connected=", d.hdmi.connected);
        field(" hpd_changes=", d.hdmi.changes);
        field(" edid_reads=", d.hdmi.reads);
        field(" edid_bytes=", d.edid_len);
    }
    if (d.mode) {
        (void)out.append(" mode=", 6);
        (void)out.append(d.mode, usr::cstr_len(d.mode));
        if (d.mode_reg) { field(" mode_reg=", d.mode_reg); field(" mode_value=", d.mode_value); }
    }
    display_status(read, d.mmio_bytes, d.boot_offset, out);
    // Bit zero is HPD1. Connector routing is board specific.
    if (d.mmio_bytes >= 0x6064u) {
        uint32_t enabled = 0, sense = 0;
        for (unsigned i = 0; i < 6; ++i) {
            const uint32_t pin = read(0x601c + 12 * i), control = read(0x6024 + 12 * i);
            if (pin == UINT32_MAX || control == UINT32_MAX) continue;
            sense |= ((pin >> 1) & 1u) << i;
            enabled |= ((control >> 28) & 1u) << i;
        }
        field(" hpd_en=", enabled);
        field(" hpd_sense=", sense);
    }

    // Juniper uses TS0 plus a signed 9-bit offset, unlike the other
    // Evergreen chips (evergreen_get_temp).
    const uint32_t thermal = read(0x72c), ts0 = read(0x760);
    if (thermal != UINT32_MAX && ts0 != UINT32_MAX) {
        const int offset = int(((thermal >> 5) & 0x1ffu) ^ 0x100u) - 256;
        const int temp = int(ts0 & 0x3ffu) / 2 + offset;
        if (temp >= 0) hex(" edge_c=", unsigned(temp));
        signed_field(" gpu_temp=", temp);
    }

    const uint32_t pm = read(0x63c), sclk = read(0x644), mclk = read(0x648);
    if (pm == UINT32_MAX || sclk == UINT32_MAX || mclk == UINT32_MAX) return;
    field(" dpm=", pm & 1u);
    field(" sclk_pm=", (pm & 1u) && !(sclk & 1u));
    field(" mclk_pm=", (pm & 1u) && !(mclk & (1u << 5)));
    field(" gfx_gate_en=", (sclk >> 7) & 1u);

    // Invert rv740_populate_sclk_value. Skip samples spanning a clock switch.
    const uint32_t pll = read(0x600), mux = read(0x604), feedback = read(0x608);
    const uint32_t post = (pll >> 20) & 0x7fu, ref = 1u + ((pll >> 4) & 63u);
    if (!(pll & 0xbu) && (mux & 0x1ffu) == 2 && post && feedback != UINT32_MAX) {
        const auto divider = 16384u * ref * post;
        const uint64_t fbdiv = feedback & 0x3ffffffu;
        field(" sclk_mul_x1000=", static_cast<uint32_t>(fbdiv * 1000 / divider));
        if (known && fbdiv && pll == read(0x600) && mux == read(0x604) && feedback == read(0x608))
            hex(" gfx_mhz=", uint32_t((fbdiv * 27 + divider/2) / divider));
    }
}

inline void attach_status(Device& d, const abi::PciDevInfo& p) {
    const auto& bar = p.bar[2];
    if (!abi::pci_bar_is_mem(p, 2) || !abi::pci_bar_va(p, 2) || (bar.flags & abi::kPciBarWc) ||
        (bar.va & 3u) || bar.va > UINTPTR_MAX - 0x763u || bar.map_size < 0x764u) return;
    d.mmio = abi::pci_bar_va(p, 2);
    d.mmio_bytes = bar.map_size <= UINTPTR_MAX - bar.va ? bar.map_size : UINTPTR_MAX - bar.va;
    d.boot_offset = p.fb_boot_off;
    d.hw_status = status;
}

} // namespace fb::juniper
