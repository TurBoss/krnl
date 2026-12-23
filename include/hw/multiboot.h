// Multiboot 1: what a loader hands to a kernel
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hw/linux_boot.h"

#include <stdint.h>

namespace hw {

inline constexpr uint32_t kMultibootMagic = 0x1BADB002, kMultibootEax = 0x2BADB002;
inline constexpr uint32_t kMultibootSearch = 8192; // the header is in these first bytes of the image, aligned to 4
inline constexpr uint32_t kMultibootMem = 1u << 0, kMultibootCmdline = 1u << 2, kMultibootMmap = 1u << 6, kMultibootVbe = 1u << 11;
inline constexpr uint32_t kMultibootFramebuffer = 1u << 12;

struct [[gnu::packed]] MultibootInfo {
    uint32_t flags, mem_lower, mem_upper, boot_device, cmdline;
    uint32_t mods_count, mods_addr, syms[4], mmap_length, mmap_addr;
    uint32_t drives_length, drives_addr, config_table, boot_loader_name, apm_table;
    uint32_t vbe_control_info, vbe_mode_info;
    uint16_t vbe_mode, vbe_interface_seg, vbe_interface_off, vbe_interface_len;
    uint64_t framebuffer_addr;
    uint32_t framebuffer_pitch, framebuffer_width, framebuffer_height;
    uint8_t  framebuffer_bpp, framebuffer_type;
};

struct [[gnu::packed]] MultibootMmapEntry {
    uint32_t size;
    uint64_t addr;
    uint64_t len;
    uint32_t type;
};

} // namespace hw
