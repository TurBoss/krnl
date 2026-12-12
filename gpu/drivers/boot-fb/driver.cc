// Generic pre-initialized boot framebuffer driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/fb_drv.h"

namespace fb {
namespace {

FbDev g_boot_fb{};

} // namespace

FbDev* probe_boot_fb(abi::IoRing& ring) {
    abi::FbBootInfo info{};
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kDevMap, 0,
                                           reinterpret_cast<uintptr_t>(&info),
                                           sizeof(info), 6, 111)) != 0) {
        return nullptr;
    }
    if (info.present == 0 || info.fb_va == 0 || info.width == 0 || info.height == 0) {
        return nullptr;
    }
    g_boot_fb = FbDev{};
    g_boot_fb.name = "boot-fb";
    g_boot_fb.hw_present = true;
    g_boot_fb.width = info.width;
    g_boot_fb.height = info.height;
    g_boot_fb.pitch = info.pitch;
    g_boot_fb.bpp = info.bpp;
    g_boot_fb.pixels = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(info.fb_va));
    g_boot_fb.fb_bytes = info.mapped_bytes;
    return &g_boot_fb;
}

} // namespace fb
