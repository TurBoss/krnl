// Pixel format metadata and conversion helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace gpu::core {

enum class PixelFormat : uint8_t {
    kUnknown = 0,
    kB8G8R8X8Unorm,
    kB8G8R8A8Unorm,
    kR8G8B8A8Unorm,
    kR5G6B5Unorm,
    kZ16Unorm,
    kZ24S8Unorm,
    kR32G32Float,
    kR32G32B32Float,
    kR32G32B32A32Float,
    kR8Unorm,
};

struct FormatInfo {
    PixelFormat fmt;
    uint8_t     bytes_per_px;
    uint8_t     channels;
    bool        is_depth;
    bool        has_alpha;
    uint32_t    virgl_fmt; // Matching VIRGL_FORMAT_* constant
};

inline constexpr FormatInfo format_info(PixelFormat fmt) {
    switch (fmt) {
        case PixelFormat::kB8G8R8A8Unorm:     return {fmt, 4,  4, false, true,  1u};
        case PixelFormat::kB8G8R8X8Unorm:     return {fmt, 4,  4, false, false, 2u};
        case PixelFormat::kR8G8B8A8Unorm:     return {fmt, 4,  4, false, true,  67u};
        case PixelFormat::kR5G6B5Unorm:       return {fmt, 2,  3, false, false, 7u};
        case PixelFormat::kZ16Unorm:          return {fmt, 2,  1, true,  false, 16u};
        case PixelFormat::kZ24S8Unorm:        return {fmt, 4,  2, true,  false, 17u};
        case PixelFormat::kR32G32Float:       return {fmt, 8,  2, false, false, 29u};
        case PixelFormat::kR32G32B32Float:    return {fmt, 12, 3, false, false, 30u};
        case PixelFormat::kR32G32B32A32Float: return {fmt, 16, 4, false, true,  31u};
        case PixelFormat::kR8Unorm:           return {fmt, 1,  1, false, false, 64u};
        default:                              return {PixelFormat::kUnknown, 0, 0, false, false, 0u};
    }
}

inline constexpr uint32_t pack_xrgb8888(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 0xFFu) {
    return (static_cast<uint32_t>(a) << 24) |
           (static_cast<uint32_t>(r) << 16) |
           (static_cast<uint32_t>(g) << 8)  |
           static_cast<uint32_t>(b);
}

inline constexpr void unpack_rgb_f32(uint32_t rgb, float& r, float& g, float& b) {
    constexpr float kInv255 = 1.0f / 255.0f;
    r = static_cast<float>((rgb >> 16) & 0xFFu) * kInv255;
    g = static_cast<float>((rgb >> 8) & 0xFFu) * kInv255;
    b = static_cast<float>(rgb & 0xFFu) * kInv255;
}

} // namespace gpu::core
