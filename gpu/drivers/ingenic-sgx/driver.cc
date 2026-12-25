// PowerVR SGX540 of the Ingenic JZ4780, a render engine for the display of the SoC: it renders into the display's memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "common/klog.h"
#include "common/pci_client.h"
#include "drivers/fb_drv.h"
#include "drivers/pvr-sgx/ring_host.h"

namespace fb {

namespace {

struct Gpu {
    FbDev disp; // the display's own hooks
    pvr::sgx::Device sgx;
    pvr::sgx::Pipe pipe;
};
Gpu g_gpu;

// The display knows nothing of the frame that is still on the core
bool set_scanout(FbDev* self, uint32_t off, bool vsync) {
    return g_gpu.pipe.flush_for_flip(off) && g_gpu.disp.hw_set_scanout(self, off, vsync);
}
bool queue_scanout(FbDev* self, uint32_t off) {
    return g_gpu.pipe.flush_for_flip(off) && g_gpu.disp.hw_queue_scanout(self, off);
}
bool set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t depth) {
    return g_gpu.pipe.flush(self, false) && g_gpu.disp.hw_set_mode(self, w, h, depth);
}

void wait_idle(FbDev* self) {
    (void)g_gpu.pipe.wait_idle();
    if (g_gpu.disp.hw_wait_idle) g_gpu.disp.hw_wait_idle(self);
}

void stop(FbDev* self) {
    g_gpu.sgx.stop();
    if (g_gpu.disp.hw_stop) g_gpu.disp.hw_stop(self);
}

void status(FbDev* self, gpu::Vec<char>& out) {
    if (g_gpu.disp.hw_status) g_gpu.disp.hw_status(self, out);
    pvr::sgx::append_status(out, g_gpu.sgx, g_gpu.pipe);
}

// The display's memory in the core's surface window, as much as both have
bool map_display(const FbDev& display) {
    const uint64_t window = g_gpu.sgx.target_surface_off();
    const uint64_t bytes = (display.vram_bytes < window ? display.vram_bytes : window) & ~uint64_t{0xFFF};
    if (!display.vram_bus || !bytes || (display.vram_bus & 0xFFFu) || display.vram_bus + bytes > uint64_t{1} << 32) return false;
    if (!g_gpu.sgx.map_surface_range(0, static_cast<uint32_t>(display.vram_bus), static_cast<uint32_t>(bytes))) return false;
    g_gpu.sgx.commit_mmu();
    return true;
}

} // namespace

void attach_ingenic_sgx(abi::IoRing& ring, FbDev& display) {
    static const char* const kCompat[] = {"ingenic,jz4780-sgx540"};
    abi::PlatformDevInfo dev{};
    if (!usr::find_dt_match(ring, kCompat, dev, abi::kPlatformPvrSgx) || !dev.mmio_va) return;

    pvr::sgx::Device& sgx = g_gpu.sgx;
    pvr::sgx::PlatformOps ops;
    pvr::sgx::ring_host_ops(ops, ring, false);
    ops.core = &pvr::sgx::kSgx540;
    ops.mmio_base = static_cast<uintptr_t>(dev.mmio_va);
    ops.mmio_size = dev.mmio_size;
    if (!sgx.init(ops)) {
        usr::KlogLine(ring).s("[ingenic-sgx] no core: id 0x").x(sgx.core_id(), 8).s(" rev 0x").x(sgx.core_rev(), 8);
        return;
    }
    const bool mapped = map_display(display);
    const bool ok = sgx.init_3d() && g_gpu.pipe.init(&sgx, mapped);
    usr::KlogLine(ring).s("[ingenic-sgx] ").s(sgx.core_name()).s(" id 0x").x(sgx.core_id(), 8).s(" rev 0x").x(sgx.core_rev(), 8)
        .s(ok ? ", 3D" : ", 3D self test failed").s(": out 0x").x(sgx.self_test_outside(), 8).s(" in 0x").x(sgx.self_test_inside(), 8)
        .s(" err ").u(sgx.last_3d_err()).s(", display memory ").u(mapped ? sgx.surface_mapped_bytes() >> 20 : 0u).s(" MiB");
    if (!ok) return sgx.stop();

    g_gpu.disp = display;
    g_gpu.pipe.attach(display);
    display.hw_info = "ingenic-sgx540";
    if (display.hw_set_scanout) display.hw_set_scanout = set_scanout;
    if (display.hw_queue_scanout) display.hw_queue_scanout = queue_scanout;
    if (display.hw_set_mode) display.hw_set_mode = set_mode;
    display.hw_wait_idle = wait_idle, display.hw_stop = stop, display.hw_status = status;
}

} // namespace fb
