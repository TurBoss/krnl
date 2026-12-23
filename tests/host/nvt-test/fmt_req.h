// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Storage formats GL 3.2 core requires to be colour-renderable (table 3.12 "req. rend.", RGB10_A2UI from GL 3.3)
// as the GL stores them, and the depth formats: with GLSL the GL stores DEPTH_COMPONENT16/24 as Z24S8 and
// DEPTH_COMPONENT32F as Z32FS8 (ds_fmt), so Z16 needs no render target
#pragma once
#include "abi/drm.h"
namespace fmtreq {
using F = abi::PipeFmt;
inline constexpr struct { F f; const char* name; } kRequired[] = {
    {F::kB8G8R8A8Unorm, "RGBA8 (BGRA8)"}, {F::kR8G8B8A8Unorm, "RGBA8"}, {F::kB8G8R8A8Srgb, "SRGB8_ALPHA8 (BGRA)"},
    {F::kR8G8B8A8Srgb, "SRGB8_ALPHA8"}, {F::kR8Unorm, "R8"}, {F::kR8G8Unorm, "RG8"}, {F::kR16Unorm, "R16"},
    {F::kR16G16Unorm, "RG16"}, {F::kR16G16B16A16Unorm, "RGBA16"}, {F::kR10G10B10A2Unorm, "RGB10_A2"},
    {F::kR10G10B10A2Uint, "RGB10_A2UI"}, {F::kR16Float, "R16F"}, {F::kR16G16Float, "RG16F"},
    {F::kR16G16B16A16Float, "RGBA16F"}, {F::kR32Float, "R32F"}, {F::kR32G32Float, "RG32F"},
    {F::kR32G32B32A32Float, "RGBA32F"}, {F::kR11G11B10Float, "R11F_G11F_B10F"}, {F::kR8Uint, "R8UI"},
    {F::kR8Sint, "R8I"}, {F::kR8G8Uint, "RG8UI"}, {F::kR8G8Sint, "RG8I"}, {F::kR8G8B8A8Uint, "RGBA8UI"},
    {F::kR8G8B8A8Sint, "RGBA8I"}, {F::kR16Uint, "R16UI"}, {F::kR16Sint, "R16I"}, {F::kR16G16Uint, "RG16UI"},
    {F::kR16G16Sint, "RG16I"}, {F::kR16G16B16A16Uint, "RGBA16UI"}, {F::kR16G16B16A16Sint, "RGBA16I"},
    {F::kR32Uint, "R32UI"}, {F::kR32Sint, "R32I"}, {F::kR32G32Uint, "RG32UI"}, {F::kR32G32Sint, "RG32I"},
    {F::kR32G32B32A32Uint, "RGBA32UI"}, {F::kR32G32B32A32Sint, "RGBA32I"},
    {F::kZ24UnormS8Uint, "DEPTH24_STENCIL8"}, {F::kZ32Float, "DEPTH_COMPONENT32F"},
    {F::kZ32FloatS8X24Uint, "DEPTH32F_STENCIL8"},
};
// Names of the required formats caps(f) does not render, space separated; empty when all render
template <class Caps> void missing(Caps caps, char* out, unsigned n) {
    unsigned at = 0;
    out[0] = 0;
    for (const auto& r : kRequired) {
        if (caps(r.f) & abi::kFmtCapRender) continue;
        for (const char* c = r.name; *c && at + 2 < n; ++c) out[at++] = *c;
        if (at + 2 < n) out[at++] = ' ';
        out[at] = 0;
    }
}
} // namespace fmtreq
