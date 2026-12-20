// Firmware scanout on Juniper XT with optional native acceleration.
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/fb_drv.h"
#include "fixed.h"
#include "power.h"

namespace fb {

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
