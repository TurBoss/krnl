// Firmware HDMI framebuffer console for the PINE A64+
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hal/fdt.h"
#include "../../common/fb_text.h"

namespace pine {

struct BootScreen : hal::FbText {
    uint64_t phys = 0;
    uint64_t size = 0;
    bool hdmi = false;

    void discover(const hal::fdt::FdtView& fdt) {
        fdt.walk([&](const hal::fdt::Node& node) {
            if (phys || !node.is_okay() || !node.has_compatible("simple-framebuffer")) return;
            uint32_t len = 0;
            const auto* format = node.prop("format", &len);
            if (len != sizeof("x8r8g8b8") || format[len - 1] ||
                !hal::fdt::detail::str_eq(reinterpret_cast<const char*>(format), "x8r8g8b8")) return;

            const uint32_t w = node.prop_u32("width"), h = node.prop_u32("height");
            const uint32_t pitch = node.prop_u32("stride");
            const uint64_t bytes = static_cast<uint64_t>(pitch) * h;
            uint64_t addr = 0, capacity = 0;
            if (w < 8 || h < 16 || w > 4096 || h > 2160 || pitch % 4 ||
                pitch < w * 4 || bytes > 32 * 1024 * 1024 ||
                !node.get_reg(0, addr, capacity) || capacity < bytes || addr % 4 ||
                addr < 0x48000000 || addr >= 0xc0000000 || bytes > 0xc0000000 - addr) return;

            const auto* pipeline = node.prop("allwinner,pipeline", &len);
            hdmi = pipeline && len == sizeof("mixer1-lcd1-hdmi") && !pipeline[len - 1] &&
                   hal::fdt::detail::str_eq(reinterpret_cast<const char*>(pipeline), "mixer1-lcd1-hdmi");
            phys = addr;
            size = bytes;
            width = w;
            height = h;
            stride = pitch / 4;
        });
    }

    void write(const char* str, size_t len) {
        FbText::write(str, len);
        if (pixels) asm volatile("dsb st" ::: "memory");
    }
};

} // namespace pine
