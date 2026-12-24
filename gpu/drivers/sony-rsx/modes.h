// PS3 RSX display modes: the ps3av mode for a requested size, and the DRM mode list
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/drm.h"
#include "hw/ps3av.h"

namespace fb::rsx {

namespace av = hw::ps3av;

// The further LV1 timings (ids 14-17) are refused for unknown partitions (ps3rsx_kms.c:60): offered only when in use
inline bool offered(const av::Mode& m, uint32_t current) {
    return m.id <= 13 || m.id == (current & av::kModeMask);
}

// The current mode if it has the size, else the one of the same refresh family, progressive before interlaced
inline uint32_t pick(uint32_t width, uint32_t height, uint32_t current) {
    const av::Mode* cur = av::mode(current);
    if (cur && cur->width == width && cur->height == height) return cur->id;
    const bool fifty = cur && cur->refresh == 50;
    const av::Mode* best = nullptr;
    auto score = [&](const av::Mode& m) { return ((m.refresh == 50) == fifty ? 2 : 0) + (m.interlace ? 0 : 1); };
    for (const av::Mode& m : av::kModes) {
        if (m.width != width || m.height != height || !offered(m, current)) continue;
        if (!best || score(m) > score(*best)) best = &m;
    }
    return best ? best->id : 0;
}

inline abi::DrmModeInfo drm_mode(const av::Mode& m, bool current) {
    abi::DrmModeInfo info{};
    info.width = m.width;
    info.height = m.height;
    info.refresh_hz = m.refresh;
    info.clock_khz = (1000000000u + m.pixclock / 2) / m.pixclock;
    info.hsync_start = static_cast<uint16_t>(m.width + m.right);
    info.hsync_end = static_cast<uint16_t>(info.hsync_start + m.hsync);
    info.htotal = static_cast<uint16_t>(info.hsync_end + m.left);
    info.vsync_start = static_cast<uint16_t>(m.height + m.lower);
    info.vsync_end = static_cast<uint16_t>(info.vsync_start + m.vsync);
    info.vtotal = static_cast<uint16_t>(info.vsync_end + m.upper);
    info.flags = static_cast<uint16_t>((m.hsync_pos ? abi::kDrmModeFlagPHSync : abi::kDrmModeFlagNHSync) |
                                       (m.vsync_pos ? abi::kDrmModeFlagPVSync : abi::kDrmModeFlagNVSync));
    if (current) info.flags |= abi::kDrmModeFlagCurrent | abi::kDrmModeFlagPreferred;
    return info;
}

// Of the modes with m's size and refresh: the current one, else the first progressive, else the first
inline const av::Mode* representative(const av::Mode& m, uint32_t current) {
    const av::Mode* best = nullptr;
    for (const av::Mode& o : av::kModes) {
        if (o.width != m.width || o.height != m.height || o.refresh != m.refresh || !offered(o, current)) continue;
        if (o.id == (current & av::kModeMask)) return &o;
        if (!best || (best->interlace && !o.interlace)) best = &o;
    }
    return best;
}

// One entry per size and refresh that fits into the local memory
template <class Push> void modes(uint32_t current, uint64_t vram_bytes, Push&& push) {
    for (const av::Mode& m : av::kModes) {
        if (!offered(m, current) || uint64_t{m.width} * m.height * 4u > vram_bytes) continue;
        if (representative(m, current) == &m) push(drm_mode(m, m.id == (current & av::kModeMask)));
    }
}

} // namespace fb::rsx
