// 3dfx Voodoo Graphics (SST-1) and Voodoo2 (CVG): probe and display
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Both are add-on cards behind the VGA card: a relay passes the VGA output through until the Voodoo drives the
// monitor. The screen is colour buffer 0 of the mode, read and written through the linear frame buffer in BAR0 with
// rows of 2048 bytes. The card is served by a gpu-srv instance of its own (pci=), never as the console.

#include "drivers/3dfx-voodoo/voodoo_internal.h"

namespace fb::voodoo {

namespace {

struct Res {
    uint16_t w, h, hz;
};
// VESA DMT timings the DAC and the buffers may carry, largest first
constexpr Res kModes[] = {{1024, 768, 85}, {1024, 768, 75}, {1024, 768, 70}, {1024, 768, 60}, {800, 600, 85}, {800, 600, 75},
                          {800, 600, 72},  {800, 600, 60},  {640, 480, 85},  {640, 480, 75},  {640, 480, 72}, {640, 480, 60}};

// Without DDC the lowest refresh of a size
bool mode_of(const VoodooDev* d, uint32_t w, uint32_t h, modes::ModeTiming& out) {
    for (size_t i = sizeof(kModes) / sizeof(kModes[0]); i--;) {
        const Res& r = kModes[i];
        if (r.w == w && r.h == h && modes::mode_dmt(r.w, r.h, r.hz, false, out) && sst_mode_fits(d, out)) return true;
    }
    return false;
}

void get_modes(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out) {
    const VoodooDev* d = dev_of(self);
    for (const Res& r : kModes) {
        modes::ModeTiming m;
        if (!modes::mode_dmt(r.w, r.h, r.hz, false, m) || !sst_mode_fits(d, m)) continue;
        abi::DrmModeInfo o{};
        o.width = m.hdisplay, o.height = m.vdisplay, o.refresh_hz = modes::mode_refresh(m), o.clock_khz = m.clock;
        o.hsync_start = m.hsync_start, o.hsync_end = m.hsync_end, o.htotal = m.htotal;
        o.vsync_start = m.vsync_start, o.vsync_end = m.vsync_end, o.vtotal = m.vtotal;
        o.flags = m.hdisplay == d->sst.mode.hdisplay && m.vdisplay == d->sst.mode.vdisplay && m.clock == d->sst.mode.clock ? abi::kDrmModeFlagPreferred : 0;
        (void)out.push(o);
    }
}

bool set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth) {
    VoodooDev* d = dev_of(self);
    modes::ModeTiming m;
    if (depth != 16 || !mode_of(d, width, height, m)) return false;
    self->hw_wait_idle(self); // the command FIFO moves with the buffers
    if (!sst_apply_mode(d, &m)) {
        (void)sst_apply_mode(d, nullptr);
        return false;
    }
    d->base.width = width, d->base.height = height, d->base.pitch = kSstLfbStride;
    (void)self->set_depth(16);
    d->base.fb_bytes = d->base.vram_bytes = size_t{kSstLfbStride} * height;
    if (d->base.hw_3d_accel) d->base.vram_bytes = sst_slot(3); // the buffers as BOs (sst_3d.cc)
    return true;
}

bool set_scanout(FbDev* self, uint32_t off, bool) {
    if (off || !dev_of(self)->sst.mode.hdisplay) return false;
    sst_relay_release(dev_of(self));
    return true;
}

void last_client(FbDev* self) { sst_relay_release(dev_of(self)); }
void cpu_client(FbDev* self) { sst_relay_take(dev_of(self)); }

// gpu-srv ends: the VGA card gets the monitor back
void stop(FbDev* self) {
    if (!self->hw_lost) self->hw_wait_idle(self);
    sst_shutdown(dev_of(self));
}

void status(FbDev* self, gpu::Vec<char>& out) {
    const VoodooDev* d = dev_of(self);
    auto put = [&](const char* s) {
        while (*s) (void)out.push(*s++);
    };
    auto num = [&](uint64_t v) {
        char b[24];
        int n = 0;
        do b[n++] = static_cast<char>('0' + v % 10), v /= 10;
        while (v);
        while (n) (void)out.push(b[--n]);
    };
    static constexpr const char* kDac[] = {"none", "ICS5342", "ATT20C409", "TVP3409"};
    put(" dac="), put(kDac[static_cast<uint32_t>(d->sst.dac)]), put(" fb_kb="), num(d->sst.fb_size >> 10), put(" tmus="), num(d->tmus);
    put(" tmu0_kb="), num(d->sst.tmu_size[0] >> 10), put(" tmu1_kb="), num(d->sst.tmu_size[1] >> 10);
    put(" grxclk="), num(d->sst.grxclk), put(" relay="), put(d->sst.relay ? "voodoo" : "vga");
}

} // namespace

// The chip set up, the hooks and the largest size at 60 Hz the frame buffer holds; d has chip, mmio and bdf
FbDev* sst_open(VoodooDev& d) {
    d.max_clock = 135000; // the DACs of the boards
    if (!sst_init(&d)) return nullptr;
    d.base.hw_present = true;
    d.base.pixels = reinterpret_cast<volatile uint32_t*>(d.mmio + kSstLfb);
    d.base.depths = kDepth16;
    d.base.hw_set_mode = set_mode, d.base.hw_get_modes = get_modes, d.base.hw_set_scanout = set_scanout;
    d.base.hw_stop = stop, d.base.hw_status = status, d.base.hw_last_client = last_client, d.base.hw_cpu_client = cpu_client;
    // batches through the command FIFO, on Voodoo Graphics written as registers at once (sst_direct_put)
    d.base.hw_wait_idle = vd_wait_idle, d.base.hw_flush = vd_flush, d.base.hw_fence = vd_fence, d.base.hw_fence_passed = vd_fence_passed;
    d.base.hw_work = vd_work;
    if (is_cvg(&d)) { // the blitter
        d.base.hw_2d_accel = true;
        d.base.hw_fill_rect = sst_fill, d.base.hw_blit_2d = sst_blit, d.base.hw_fill_area = sst_fill_area, d.base.hw_copy_area = sst_copy_area;
    }
    init_pipe(&d);
    if (d.ring)
        usr::KlogLine(*d.ring).s("[3dfx] ").s(d.base.name).s(", ").u(d.sst.fb_size >> 10).s(" KiB frame buffer, ").u(d.tmus).s(d.tmus > 1 ? " TMUs of " : " TMU of ")
            .u(d.sst.tmu_size[0] >> 10).s(d.tmus > 1 ? " + " : "").u(d.tmus > 1 ? d.sst.tmu_size[1] >> 10 : 0).s(" KiB; the kernel log stays on the VGA card");
    for (const Res& r : kModes) {
        modes::ModeTiming m;
        if (r.hz == 60 && modes::mode_dmt(r.w, r.h, r.hz, false, m) && sst_mode_fits(&d, m) && set_mode(&d.base, r.w, r.h, 16)) return &d.base;
    }
    sst_shutdown(&d);
    return nullptr;
}

FbDev* sst_probe(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const bool cvg = pinfo.device == abi::kPciDev3dfxVoodoo2;
    const char* name = cvg ? "3dfx-voodoo2" : "3dfx-voodoo1";
    if (g_probe_scope.bdf != abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func)) { // no VGA decode: not the console
        usr::KlogLine(ring).s("[3dfx] ").s(name).s(" found, left to its own gpu-srv instance");
        return nullptr;
    }
    if (!abi::pci_bar_va(pinfo, 0) || pinfo.bar[0].size < (16u << 20)) return nullptr;
    VoodooDev& d = g_voodoo;
    d = VoodooDev{};
    d.ring = &ring, d.mmio = abi::pci_bar_va(pinfo, 0), d.device = pinfo.device, d.rev = pinfo.rev;
    d.chip = cvg ? Chip::kCvg : Chip::kSst1, d.base.name = name;
    d.sst.bdf = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func);
    return sst_open(d);
}

} // namespace fb::voodoo
