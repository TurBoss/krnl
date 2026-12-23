// NVIDIA Tegra20/30 GPU driver: probe, display hooks, 2D and 3D attach
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/fdt_prop.h"
#include "common/klog.h"
#include "common/pci_client.h"
#include "drivers/fb_drv.h"
#include "drivers/nvidia-tegra/accel2d.h"
#include "drivers/nvidia-tegra/core_krnl.h"
#include "drivers/nvidia-tegra/dc.h"

namespace fb {

namespace {

using namespace tegra;

// Tegra20: everything lives in the 32 MiB GART aperture
constexpr uint32_t kVramT30 = 128u << 20, kVramT20 = 16u << 20;
constexpr uint32_t kPitchAlign = 256; // linear and tiled scanout alike

struct Gpu {
    FbDev fb;
    Display disp;
    gpu::Vec<modes::ModeTiming> modes;
    bool active = false;
};
Gpu g_gpu;

bool compat_is(const abi::PlatformDevInfo& d, bool t30, const char* suffix) {
    char c[32] = "nvidia,tegra20-";
    if (t30) c[13] = '3';
    size_t n = 15;
    for (size_t i = 0; suffix[i] && n + 1 < sizeof c; ++i) c[n++] = suffix[i];
    c[n] = '\0';
    return usr::dt_compat_is(d, c);
}

// DC heads by address (DC A 0x54200000, DC B 0x54240000), HDMI, and through the HDMI node's phandles the DDC I2C
// bus and the hotplug GPIO
DisplayBlocks display_blocks(abi::IoRing& ring, bool t30) {
    DisplayBlocks b;
    struct Dev {
        uint32_t index;
        uintptr_t va;
        uint32_t clock_hz;
    };
    gpu::Vec<Dev> devs;
    uint32_t hdmi = ~0u;
    usr::for_each_platform_dev(ring, [&](uint32_t i, const abi::PlatformDevInfo& d) {
        const uintptr_t va = static_cast<uintptr_t>(d.mmio_va);
        if (!va) return true;
        if (compat_is(d, t30, "dc")) b.dc[d.mmio_phys == 0x54240000u ? 1 : 0] = va;
        else if (compat_is(d, t30, "hdmi")) b.hdmi = va, hdmi = i;
        return devs.push({i, va, d.clock_hz});
    }, abi::kPlatformTegra);
    if (hdmi == ~0u) return b;
    auto dev = [&](uint32_t index) -> const Dev* {
        for (size_t i = 0; i < devs.size(); ++i)
            if (devs[i].index == index) return &devs[i];
        return nullptr;
    };
    abi::DtPhandleTarget t{};
    gpu::Vec<uint32_t> cells;
    if (usr::dt_phandle(ring, hdmi, "nvidia,ddc-i2c-bus", nullptr, 0, t, cells) >= 0)
        if (const Dev* d = dev(t.dev_index)) b.i2c = d->va, b.i2c_phys = static_cast<uint32_t>(t.mmio_phys), b.ddc_hz = d->clock_hz;
    // GPIO specifier: pin, flags bit 0 active low; banks of 32 pins, 7 on Tegra20, 8 on Tegra30 (Linux dtsi gpio)
    if (usr::dt_phandle(ring, hdmi, "nvidia,hpd-gpio", "#gpio-cells", 0, t, cells) >= 0 && cells.size() >= 2 &&
        cells[0] < (t30 ? 8u : 7u) * 32u)
        if (const Dev* d = dev(t.dev_index)) b.hpd = {d->va, cells[0], (cells[1] & 1u) != 0};
    return b;
}

bool scanout(FbDev* fb, uint64_t off, bool vsync) {
    bool tiled = false;
    uint32_t pitch = fb->pitch;
    if (g_drv.scanout_layout && !g_drv.scanout_layout(off, tiled, pitch)) tiled = false, pitch = fb->pitch;
    if (off >= g_drv.vram.bytes || uint64_t{pitch} * fb->height > g_drv.vram.bytes - off) return false;
    return display_scanout(g_gpu.disp, g_drv.iova(off), pitch, fb->width, fb->height, Format::kB8G8R8A8, tiled, vsync);
}

bool set_scanout(FbDev* fb, uint32_t off, bool vsync) { return scanout(fb, off, vsync); }
bool queue_scanout(FbDev* fb, uint32_t off) { return scanout(fb, off, false); }
bool scanout_pending(FbDev*) { return display_flip_pending(g_gpu.disp); }

const modes::ModeTiming* find_mode(uint32_t w, uint32_t h) {
    for (size_t i = 0; i < g_gpu.modes.size(); ++i)
        if (g_gpu.modes[i].hdisplay == w && g_gpu.modes[i].vdisplay == h) return &g_gpu.modes[i];
    return nullptr;
}

bool apply_mode(FbDev& fb, const modes::ModeTiming& m) {
    const uint32_t pitch = (m.hdisplay * 4u + kPitchAlign - 1u) & ~(kPitchAlign - 1u);
    const uint64_t bytes = uint64_t{pitch} * align_up(m.vdisplay, kTileRows);
    if (bytes > g_drv.vram.bytes) return false;
    (void)gr2d_idle(g_drv);
    if (!(g_gpu.disp.active && !__builtin_memcmp(&g_gpu.disp.mode, &m, sizeof m)) && !display_set_mode(g_gpu.disp, m))
        return false;
    fb.width = m.hdisplay, fb.height = m.vdisplay, fb.pitch = pitch;
    (void)fb.set_depth(32);
    fb.fb_bytes = static_cast<size_t>((bytes + kPage - 1u) & ~uint64_t{kPage - 1u});
    return display_scanout(g_gpu.disp, g_drv.vram.iova, pitch, m.hdisplay, m.vdisplay, Format::kB8G8R8A8, false, true);
}

bool set_mode(FbDev* fb, uint32_t w, uint32_t h, uint32_t depth) {
    const modes::ModeTiming* m = depth == 32 ? find_mode(w, h) : nullptr;
    return m && apply_mode(*fb, *m);
}

void get_modes(FbDev* fb, gpu::Vec<abi::DrmModeInfo>& out) {
    for (size_t i = 0; i < g_gpu.modes.size(); ++i) {
        const modes::ModeTiming& m = g_gpu.modes[i];
        abi::DrmModeInfo info{};
        info.width = m.hdisplay, info.height = m.vdisplay;
        info.refresh_hz = modes::mode_refresh(m), info.clock_khz = m.clock;
        info.hsync_start = m.hsync_start, info.hsync_end = m.hsync_end, info.htotal = m.htotal;
        info.vsync_start = m.vsync_start, info.vsync_end = m.vsync_end, info.vtotal = m.vtotal;
        info.flags = (m.flags & modes::kModeNHSync ? abi::kDrmModeFlagNHSync : abi::kDrmModeFlagPHSync) |
                     (m.flags & modes::kModeNVSync ? abi::kDrmModeFlagNVSync : abi::kDrmModeFlagPVSync);
        if (m.preferred) info.flags |= abi::kDrmModeFlagPreferred;
        if (m.hdisplay == fb->width && m.vdisplay == fb->height) info.flags |= abi::kDrmModeFlagCurrent;
        (void)out.push(info);
    }
}

void status(FbDev*, gpu::Vec<char>& out) {
    const Display& d = g_gpu.disp;
    (void)out.fmt("head %u %s %s%s, %ux%u %u kHz, vram %u MiB at iova 0x%08x, gr2d %u gr3d %u\n", d.head,
                  d.hdmi_sink ? "HDMI" : "DVI", d.took_over ? "taken over" : "mode set", d.ddc_ok ? "" : ", no DDC",
                  d.mode.hdisplay, d.mode.vdisplay, d.mode.clock, g_drv.vram.bytes >> 20, g_drv.vram.iova,
                  syncpt_read(g_drv.dev.host, kSyncpt2d), syncpt_read(g_drv.dev.host, kSyncpt3d));
}

} // namespace

FbDev* probe_nvidia_tegra(abi::IoRing& ring, const abi::PlatformDevInfo& dev) {
    if (g_gpu.active || dev.kind != abi::kPlatformTegra) return nullptr;
    const bool t30 = usr::dt_compat_is(dev, "nvidia,tegra30-dc");
    if (!t30 && !usr::dt_compat_is(dev, "nvidia,tegra20-dc")) return nullptr;
    if (!core_map(ring, t30, g_drv)) return nullptr;
    const DisplayBlocks blk = display_blocks(ring, t30);
    if (!blk.hdmi || (!blk.dc[0] && !blk.dc[1])) {
        usr::KlogLine(ring).s("[nvidia-tegra] no DC/HDMI");
        return nullptr;
    }
    // Before the SMMU translates DC addresses: a bootloader picture is switched off here
    if (!display_probe(g_drv.dev.soc, g_gpu.disp, blk) || !core_start(g_drv, t30 ? kVramT30 : kVramT20)) return nullptr;
    if (!display_modes(g_gpu.disp, g_gpu.modes) || g_gpu.modes.empty()) {
        usr::KlogLine(ring).s("[nvidia-tegra] no HDMI sink");
        return nullptr;
    }
    FbDev& fb = g_gpu.fb;
    fb = FbDev{};
    fb.name = "nvidia-tegra";
    fb.hw_present = true;
    fb.hw_info = t30 ? "NVIDIA Tegra30 host1x + DC + HDMI" : "NVIDIA Tegra20 host1x + DC + HDMI";
    fb.pixels = reinterpret_cast<volatile uint32_t*>(g_drv.vram.cpu);
    fb.vram_bytes = g_drv.vram.bytes;
    fb.fb_dma = g_drv.vram.iova;
    __builtin_memset(g_drv.vram.cpu, 0, g_drv.vram.bytes);
    // Keep the running timing of the bootloader, else the preferred mode
    const modes::ModeTiming* m = g_gpu.disp.took_over ? &g_gpu.disp.mode : &g_gpu.modes[0];
    if (!apply_mode(fb, *m) && !(m != &g_gpu.modes[0] && apply_mode(fb, g_gpu.modes[0]))) {
        usr::KlogLine(ring).s("[nvidia-tegra] mode set failed");
        return nullptr;
    }
    fb.hw_set_mode = set_mode;
    fb.hw_get_modes = get_modes;
    fb.hw_set_scanout = set_scanout;
    fb.hw_queue_scanout = queue_scanout;
    fb.hw_scanout_pending = scanout_pending;
    fb.hw_status = status;
    attach_2d(fb, g_drv);
    attach_gr3d(fb, g_drv);
    g_gpu.active = true;
    usr::KlogLine(ring).s("[nvidia-tegra] ").u(fb.width).s("x").u(fb.height).s(" on head ").u(g_gpu.disp.head)
        .s(g_gpu.disp.hdmi_sink ? " HDMI" : " DVI");
    return &fb;
}

} // namespace fb
