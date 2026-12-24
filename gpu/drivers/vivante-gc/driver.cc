// Vivante GC render engine attached to the display of the SoC
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/platform.h"
#include "common/klog.h"
#include "common/pci_client.h"
#include "common/ring_client.h"
#include "drivers/fb_drv.h"
#include "drivers/vivante-gc/draw.h"
#include "drivers/vivante-gc/pipe.h"
#include "drivers/vivante-gc/selftest.h"

namespace fb {

namespace viv {
Device g_dev;
Batch g_batch;
}

using namespace viv;

namespace {

bool fail(abi::IoRing& ring, const char* why) {
    usr::KlogLine(ring).s("vivante-gc: ").s(why);
    return false;
}

bool bring_up(abi::IoRing& ring, const abi::PlatformDevInfo& gpu, Device& d) {
    if (!gpu.mmio_va || gpu.mmio_size < 0x800) return fail(ring, "no register window");
    d.ring = &ring, d.mmio = static_cast<uintptr_t>(gpu.mmio_va), d.irq = gpu.irq;
    // Clocks and the power domain come from the platform; a core without them reads 0
    if (!identify(d)) return fail(ring, "unknown core or no clock");
    log_ident(d);
    if (!d.id.has(Feat::kPipe3d)) return fail(ring, "no 3D pipe");
    if (!reset(d)) return fail(ring, "reset failed");
    hw_init(d);
    if (!mmu_init(d)) return fail(ring, "no memory for the MMU and ring");
    d.irq_claimed = d.irq && usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, d.irq, 0, 0, 0, 0)) == 0;
    if (!start(d)) return fail(ring, "MMU or front end did not start");
    d.ready = true;
    return true;
}

} // namespace

// The platform device of the GPU, matched by its devicetree compatible
void attach_vivante_gc(abi::IoRing& ring, FbDev& display) {
    static const char* const kCompat[] = {"vivante,gc"};
    abi::PlatformDevInfo gpu{};
    if (!usr::find_dt_match(ring, kCompat, gpu)) return;
    if (!bring_up(ring, gpu, g_dev) || !selftest(g_dev, g_batch)) return void(g_dev.ready = false);
    if (!attach_pipe(display, g_dev)) return void(usr::KlogLine(ring).s("vivante-gc: no GPU address space for the display"));
    if (!attach_draw(display, g_dev)) return void(usr::KlogLine(ring).s("vivante-gc: no memory for the draws"));
    display.hw_info = "vivante-gc";
    usr::KlogLine(ring).s("vivante-gc: ring, MMU and resolve engine work").s(g_dev.irq_claimed ? ", irq" : ", polled");
}

} // namespace fb
