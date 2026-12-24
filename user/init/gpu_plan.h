// Which display device is card 0 and which get a gpu-srv instance of their own
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stddef.h>

namespace init {

struct GpuCand {
    bool vga_class = false; // class 03, subclass 00
    bool routed = false;    // legacy VGA reaches it
    bool addon = false;     // a 3D add-on without VGA decode (Voodoo Graphics, Voodoo2)
};

struct GpuPlan {
    static constexpr size_t kNone = ~size_t{0};
    bool split = false;   // an instance per device; false: one gpu-srv with its default arguments, as with one device
    size_t card0 = kNone; // the device of card 0; kNone: card 0 keeps its default arguments (all devices, console)
    bool own_instance(size_t i) const { return split && i != card0; }
};

// Card 0 is the first routed VGA-class device, else the first VGA-class one, else the first that is not an add-on; an
// add-on is never card 0 and always gets its own instance
inline GpuPlan plan_gpu_cards(const GpuCand* d, size_t n) {
    GpuPlan p;
    size_t routed = GpuPlan::kNone, vga = GpuPlan::kNone, main = GpuPlan::kNone;
    bool addons = false;
    for (size_t i = 0; i < n; ++i) {
        if (d[i].vga_class && d[i].routed && routed == GpuPlan::kNone) routed = i;
        if (d[i].vga_class && vga == GpuPlan::kNone) vga = i;
        if (!d[i].addon && main == GpuPlan::kNone) main = i;
        addons |= d[i].addon;
    }
    if (n < 2u && !addons) return p;
    p.split = true;
    p.card0 = routed != GpuPlan::kNone ? routed : vga != GpuPlan::kNone ? vga : main;
    return p;
}

} // namespace init
