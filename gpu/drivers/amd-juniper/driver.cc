// Firmware and native scanout on Juniper XT with optional native acceleration.
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/fb_drv.h"
#include "fixed.h"
#include "power.h"
#include "mode.h"
#include "ddc.h"

namespace fb {

static void juniper_delay(juniper::Device& d, unsigned us) {
    const auto start = usr::clock_us(*d.io);
    for (unsigned i = 0; i < 200000 && usr::clock_us(*d.io) - start < us; ++i) {}
}

static bool juniper_mode(juniper::Device& d, const juniper::Timing& t) {
    return juniper::switch_mode(d, d.scanout_capacity,
        [&](uint32_t reg) { return mmio_r32(d.mmio, reg); },
        [&](uint32_t reg, uint32_t value) { mmio_w32(d.mmio, reg, value); },
        [&](unsigned us) { juniper_delay(d, us); }, t);
}

static void juniper_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    auto& d = *static_cast<juniper::Device*>(self);
    for (const auto& t : juniper::kTimings) {
        auto m = t.mode;
        if (!d.force_modes && !d.sink.supports(m.width, m.height)) continue;
        if (m.width == d.sink.preferred_width && m.height == d.sink.preferred_height)
            m.flags |= abi::kDrmModeFlagPreferred;
        if (d.width == m.width && d.height == m.height) m.flags |= abi::kDrmModeFlagCurrent;
        (void)out.push(m);
    }
}

static void juniper_detect(juniper::Device& d, uint64_t now, bool boot = false) {
    auto read = [&](uint32_t reg) { return mmio_r32(d.mmio, reg); };
    const auto pin = read(0x604c); // HPD5
    if (pin == UINT32_MAX) return;
    auto clear = [&] {
        d.sink = {};
        d.edid_data = nullptr;
        d.edid_len = 0;
    };
    d.hdmi.sample(pin & 2, now, [&] {
        const unsigned bytes = juniper::read_edid(read,
            [&](uint32_t reg, uint32_t value) { mmio_w32(d.mmio, reg, value); },
            [&](unsigned us) { juniper_delay(d, us); }, d.edid_raw);
        d.sink = juniper::parse_edid(d.edid_raw, bytes);
        if (!d.sink.valid || !(read(0x604c) & 2)) {
            clear();
            return false;
        }
        d.edid_data = d.edid_raw;
        d.edid_len = d.sink.bytes;
        return !d.edid_raw[126] || bytes == 256;
    }, clear, boot);
}

static void juniper_display(juniper::Device& d) {
    if (d.mmio_bytes < 0x12c04 || mmio_r32(d.mmio, 0x4000) != 0x68ba1002 ||
        mmio_r32(d.mmio, 0x402c) != 0x23121787) return;
    juniper_detect(d, usr::clock_us(*d.io), true);
    // Preserve active buffers on reconnect. The client can select a new
    // advertised mode through the server's normal VRAM ownership checks.
    d.hw_poll_display = [](FbDev* self, uint64_t now) {
        juniper_detect(*static_cast<juniper::Device*>(self), now);
    };
    // Automatic selection never forces an unadvertised mode. Keep the
    // firmware scanout if the sink has no usable progressive timing.
    const auto* target = d.force_modes ? juniper::timing(1920, 1080) :
        juniper::timing(d.sink.preferred_width, d.sink.preferred_height);
    if (!target) {
        for (const auto& t : juniper::kTimings)
            if (d.sink.supports(t.mode.width, t.mode.height)) { target = &t; break; }
    }
    if (target && !juniper_mode(d, *target)) return;
    d.hw_get_modes = juniper_modes;
    d.hw_set_mode = [](FbDev* self, uint32_t w, uint32_t h, uint32_t bpp) {
        auto& dev = *static_cast<juniper::Device*>(self);
        const auto* t = juniper::timing(w, h);
        if (bpp != 32 || !t) return false;
        if (w == dev.width && h == dev.height) return true;
        if (!dev.force_modes && !dev.sink.supports(w, h)) return false;
        // Memory DPM switches MCLK against the fixed 1024x768 CRTC0 vblank timing.
        if ((mmio_r32(dev.mmio, 0x63c) & 1u) && !(mmio_r32(dev.mmio, 0x648) & (1u << 5))) return false;
        if (dev.batch.draws || (dev.queue && !(mmio_r32(dev.mmio, 0xd034) & 1))) return false;
        return juniper_mode(dev, *t);
    };
}

FbDev* probe_amd_juniper_pci(abi::IoRing& ring, const abi::PciDevInfo& p) {
    if (p.vendor != abi::kPciVendAti || p.device != abi::kPciDevAmdJuniperXt || p.cls != abi::kPciClassDisplay ||
        p.fb_boot_bar != 0 || !abi::pci_bar_is_mem(p, 0) || !abi::pci_bar_va(p, 0)) return nullptr;

    const uint64_t off = p.fb_boot_off, pitch = p.fb_boot_pitch;
    const uint64_t bytes = pitch * p.fb_boot_height;
    if (p.fb_boot_bpp != 32 || !p.fb_boot_width || !p.fb_boot_height || pitch / 4 < p.fb_boot_width ||
        ((off | pitch) & 3u) || bytes > UINT32_MAX) return nullptr;

    // The kernel can map only part of the aperture. Expose just the visible frame.
    const auto& bar = p.bar[0];
    if (off >= bar.map_size || bytes > bar.map_size - off || off > UINTPTR_MAX || bar.va > UINTPTR_MAX - off ||
        bytes - 1 > UINTPTR_MAX - (bar.va + off)) return nullptr;

    static juniper::Device d{};
    d = juniper::Device{};
    d.io = &ring;
    d.name = "amd-juniper-xt";
    d.hw_info = "firmware-scanout";
    d.hw_present = true;
    d.width = p.fb_boot_width;
    d.height = p.fb_boot_height;
    d.pitch = p.fb_boot_pitch;
    d.bpp = 32;
    d.pixels = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(bar.va + off));
    d.fb_bytes = static_cast<size_t>(bytes);
    juniper::attach_status(d, p);
    if (d.mmio && bar.map_size >= juniper::kFullHdBytes) {
        d.force_modes = juniper::requested(ring, "juniper.1080=1");
        if (d.force_modes || juniper::requested(ring, "juniper.edid=1")) {
            d.scanout_capacity = bar.map_size;
            juniper_display(d);
        }
    }
    juniper::attach_dma(d, ring, p.bar[0]);
    if (!d.hw_2d_accel) return &d;
    d.native_boot = juniper::requested(ring, "juniper.native=1");
    if (d.native_boot) {
        const bool full = juniper::requested(ring, "juniper.dpm=2");
        if (full || juniper::requested(ring, "juniper.dpm=1")) d.power = juniper::start_power(d, full);
    }
    juniper::attach_graphics(d, bar);
    // Validate offscreen before allowing either GL interface to be selected.
    if (d.native_boot && d.hw_set && juniper::start_cp(d)) juniper::triangle_test(d);
    return &d;
}

} // namespace fb
