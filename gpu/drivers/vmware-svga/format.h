// VMware SVGA3D: pipe formats as SVGA3dSurfaceFormat
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/drm.h"

namespace fb::svga {

// T:143-328; 0: the device has no such format
constexpr uint32_t svga_fmt(abi::PipeFmt f) {
    using F = abi::PipeFmt;
    switch (f) {
    case F::kB8G8R8A8Unorm: return 141;
    case F::kR8G8B8A8Unorm: return 68;
    case F::kB5G6R5Unorm: return 139;
    case F::kB4G4R4A4Unorm: return 145;
    case F::kB5G5R5A1Unorm: return 140;
    case F::kR8Unorm: return 93;
    case F::kR8G8Unorm: return 84;
    case F::kR16G16B16A16Float: return 123;
    case F::kR32G32B32A32Float: return 122;
    case F::kR32Float: return 131;
    case F::kR16Float: return 133;
    case F::kR10G10B10A2Unorm: return 126;
    case F::kZ16Unorm: return 134;
    case F::kZ24UnormS8Uint: return 80;
    case F::kZ32Float: return 76;
    case F::kBc1Unorm: return 136;
    case F::kBc2Unorm: return 137;
    case F::kBc3Unorm: return 138;
    case F::kR32G32Float: return 125;
    case F::kR32G32B32Float: return 50;
    case F::kR16G16Float: return 128;
    case F::kR8G8B8A8Snorm: return 127;
    case F::kR8G8B8A8Uint: return 70;
    case F::kR8G8B8A8Sint: return 71;
    case F::kR16G16Unorm: return 129;
    case F::kR16G16Snorm: return 130;
    case F::kR16G16B16A16Unorm: return 124;
    case F::kR16G16B16A16Snorm: return 55;
    case F::kR16G16Sint: return 74;
    case F::kR16G16B16A16Sint: return 56;
    case F::kR32Uint: return 77;
    case F::kR32G32Uint: return 58;
    case F::kR32G32B32Uint: return 51;
    case F::kR32G32B32A32Uint: return 47;
    case F::kR32Sint: return 78;
    case F::kR32G32Sint: return 59;
    case F::kR32G32B32Sint: return 52;
    case F::kR32G32B32A32Sint: return 48;
    case F::kR8Snorm: return 95;
    case F::kR8G8Snorm: return 132;
    case F::kR8Uint: return 94;
    case F::kR8Sint: return 96;
    case F::kR8G8Uint: return 85;
    case F::kR8G8Sint: return 86;
    case F::kR16Uint: return 89;
    case F::kR16Sint: return 91;
    case F::kR16G16Uint: return 73;
    case F::kR16G16B16A16Uint: return 54;
    case F::kR8G8B8A8Srgb: return 69;
    case F::kB8G8R8A8Srgb: return 115;
    case F::kZ32FloatS8X24Uint: return 61;
    case F::kBc1Srgb: return 102;
    case F::kBc2Srgb: return 104;
    case F::kBc3Srgb: return 106;
    case F::kR11G11B10Float: return 66;
    case F::kR9G9B9E5Float: return 98;
    case F::kR10G10B10A2Uint: return 65;
    case F::kBc4Unorm: return 143;
    case F::kBc4Snorm: return 109;
    case F::kBc5Unorm: return 144;
    case F::kBc5Snorm: return 112;
    case F::kR16Unorm: return 88;
    case F::kR16Snorm: return 90;
    case F::kBc6hUfloat: return 147;
    case F::kBc6hSfloat: return 148;
    case F::kBc7Unorm: return 150;
    case F::kBc7Srgb: return 151;
    default: return 0;
    }
}

constexpr bool svga_depth_fmt(uint32_t fmt) { return fmt == 134 || fmt == 80 || fmt == 76 || fmt == 61; }
// Formats the screen shows (vmwgfx_kms.c: 32 bits per pixel, alpha ignored)
constexpr bool svga_scanout_fmt(uint32_t fmt) { return fmt == 141 || fmt == 142; }

} // namespace fb::svga
