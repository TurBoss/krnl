// Intel Xe integrated display: the plane the firmware set up shows the framebuffer pool, flips on that plane
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "display.h"
#include "drivers/intel-common/render.h"
#include "core/mem.h"

namespace fb::xe {

namespace {

// Plane 1 and pipe registers of pipe A, the next pipe 0x1000 above (TGL vol 2c PLANE_CTL, PLANE_STRIDE, PLANE_SIZE,
// PLANE_OFFSET, PLANE_SURF, PLANE_SURFLIVE, PIPE_FRMCNT).
constexpr uint32_t kPipes = 4, kPipeStride = 0x1000;
constexpr uint32_t kCtl = 0x70180, kStride = 0x70188, kSize = 0x70190, kSurf = 0x7019c, kOffset = 0x701a4;
constexpr uint32_t kSurfLive = 0x701ac, kFrmCnt = 0x70040;
constexpr uint32_t kCtlEnable = 1u << 31, kCtlFormat = 0x1fu << 23, kCtlRgb8888 = 8u << 23, kCtlRgbx = 1u << 20;
constexpr uint32_t kCtlTiling = 7u << 10;
constexpr uint32_t kStrideUnit = 64, kSurfAlign = 256 * 1024, kMaxHeadless = 8192;

uint32_t at(const Device& d, uint32_t r) { return r + static_cast<uint32_t>(d.fw_pipe) * kPipeStride; }

void flush_wc(Device& d) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    (void)d.rd(kFrmCnt); // posts the write-combined aperture writes
}

void clear(Device& d, uint64_t bytes) {
    auto* px = reinterpret_cast<volatile uint64_t*>(cpu_ptr(d, d.scanout.lmem));
    for (uint64_t i = 0; i < bytes / 8; ++i) px[i] = 0;
    flush_wc(d);
}

// The enabled plane 1 that scans out the firmware framebuffer: linear XRGB 8888 at its GGTT address.
bool find_plane(Device& d, uint32_t& w, uint32_t& h, uint32_t& pitch) {
    for (uint32_t pipe = 0; pipe < kPipes; ++pipe) {
        d.fw_pipe = static_cast<int8_t>(pipe);
        const uint32_t ctl = d.rd(at(d, kCtl));
        if (!(ctl & kCtlEnable) || (d.rd(at(d, kSurf)) & ~0xfffu) != d.fw_gtt) continue;
        const uint32_t size = d.rd(at(d, kSize));
        w = (size & 0x1fff) + 1, h = (size >> 16 & 0x1fff) + 1, pitch = (d.rd(at(d, kStride)) & 0x7ff) * kStrideUnit;
        if ((ctl & (kCtlFormat | kCtlRgbx | kCtlTiling)) != kCtlRgb8888 || d.rd(at(d, kOffset)) || pitch < w * 4 ||
            uint64_t{pitch} * h > d.fw_bytes) {
            d.log("display: firmware plane on pipe ", pipe, " has an unsupported layout, PLANE_CTL ", ctl);
            break;
        }
        return true;
    }
    d.fw_pipe = -1;
    return false;
}

bool set_mode_hook(FbDev* self, uint32_t width, uint32_t height, uint32_t bpp) {
    Device& d = dev(self);
    if (bpp != 32) return false;
    if (d.fw_pipe >= 0) return width == self->width && height == self->height; // no watermarks for other layouts
    if (!width || !height || width > kMaxHeadless || height > kMaxHeadless) return false;
    const uint32_t pitch = (width * 4 + kStrideUnit - 1) & ~(kStrideUnit - 1);
    if (uint64_t{pitch} * height > d.scanout.size) return false;
    clear(d, uint64_t{pitch} * height);
    self->width = width, self->height = height, self->pitch = pitch;
    self->fb_bytes = static_cast<size_t>(pitch) * height;
    return true;
}

bool set_scanout_hook(FbDev* self, uint32_t vram_off, bool vsync) {
    Device& d = dev(self);
    if (static_cast<uint64_t>(vram_off) + d.base.fb_bytes > d.scanout.size || vram_off % kSurfAlign) return false;
    if (d.r3d && !before_gpu_read(d, {vram_off, d.base.fb_bytes})) return false;
    if (!gpu_idle(d)) return false;
    if (d.fw_pipe >= 0) {
        flush_wc(d);
        const uint32_t frame = d.rd(at(d, kFrmCnt));
        d.wr(at(d, kSurf), static_cast<uint32_t>(d.scanout.gtt + vram_off));
        if (vsync) (void)d.wait_for([&] { return d.rd(at(d, kFrmCnt)) != frame; }, 100000);
    }
    d.shown = vram_off;
    return true;
}

} // namespace

// The pool replaces the firmware framebuffer on its plane, otherwise the GPU works on a framebuffer nobody sees.
// No modeset for display 12/13 yet: the firmware mode stays.
bool fw_display_init(Device& d) {
    d.disp = gpu::make<Display>();
    if (!d.disp) return d.fail("display: out of memory");
    FbDev& b = d.base;
    b.bpp = 32;
    uint32_t w = 0, h = 0, pitch = 0;
    if (!d.fw_bytes || !find_plane(d, w, h, pitch)) {
        if (d.fw_bytes) igpu_fw_release(d);
        d.log("display: no firmware plane, headless");
        return set_mode_hook(&b, 1920, 1080, 32) || d.fail("display: pool too small");
    }
    if (uint64_t{pitch} * h > d.scanout.size) return d.fail("display: firmware mode exceeds the pool");
    clear(d, uint64_t{pitch} * h);
    d.wr(at(d, kSurf), static_cast<uint32_t>(d.scanout.gtt));
    if (!d.wait(at(d, kSurfLive), ~0xfffu, static_cast<uint32_t>(d.scanout.gtt), 200000)) {
        d.wr(at(d, kSurf), static_cast<uint32_t>(d.fw_gtt));
        d.fw_pipe = -1;
        return d.fail("display: firmware plane did not take the pool");
    }
    igpu_fw_release(d);
    b.width = w, b.height = h, b.pitch = pitch;
    b.fb_bytes = static_cast<size_t>(pitch) * h;
    d.log("display: firmware mode ", w, " x ", h);
    d.log("display: on pipe ", static_cast<uint32_t>(d.fw_pipe));
    return true;
}

void fw_display_hook(Device& d) {
    FbDev& b = d.base;
    b.hw_set_mode = set_mode_hook;
    b.hw_set_scanout = set_scanout_hook;
    b.scanout_align = kSurfAlign;
}

} // namespace fb::xe
