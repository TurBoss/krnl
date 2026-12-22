// S3 ViRGE family: texture layout and the triangle register block
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The engine samples one square level of 2^s texels with rows of texel bytes << s (databook 15.4.8.1); the mipmap
// layout of the M*TPP filters is not described, levels are separate squares and picked per triangle (as the Mesa
// driver). Non-square levels are padded: copies of the image for wrapping, the border colour else.
#pragma once

#include "core/shader/fmath.h"
#include "drivers/s3-common/s3_env.h"
#include "drivers/s3-virge/virge.h"

namespace fb::virge {

namespace fm = gpu::fmath;
using namespace fb::fixed;
using abi::PipeEnvOp;
using s3::Env;

struct TexFmt {
    uint32_t cmd = 0, bytes = 0;
};
inline bool tex_fmt(PipeFmt f, TexFmt& out) {
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: out = {kTexArgb8888, 4}; return true;
    case PipeFmt::kB4G4R4A4Unorm: out = {kTexArgb4444, 2}; return true;
    case PipeFmt::kB5G5R5A1Unorm: out = {kTexArgb1555, 2}; return true;
    default: return false;
    }
}

inline uint32_t dim(uint32_t d, uint32_t l) { return d >> l ? d >> l : 1u; }

// log2 of the square of a level: its larger side, rows of at least 8 bytes (base registers take quadwords)
inline uint32_t square_log2(const TexFmt& f, uint32_t pw, uint32_t ph) {
    uint32_t s = log2_floor(pw > ph ? pw : ph);
    while ((f.bytes << s) < 8u) ++s;
    return s;
}
inline uint32_t square_bytes(const TexFmt& f, uint32_t s) { return (f.bytes << s) << s; }
inline uint32_t tex_level_offset(const TexFmt& f, const pipe::Texture& t, uint32_t l) {
    uint32_t o = 0;
    for (uint32_t i = 0; i < l; ++i) o += square_bytes(f, square_log2(f, dim(t.width, i), dim(t.height, i)));
    return o;
}
// The padding behind the levels: kPadMagic | kPadRepeat, then the border texel
constexpr uint32_t kPadMagic = 0x56500000u, kPadMask = 0xfffffffeu, kPadRepeat = 1u, kPadBytes = 8;
inline uint64_t tex_size(const TexFmt& f, const pipe::Texture& t) { return tex_level_offset(f, t, t.levels) + kPadBytes; }

// The border colour in the texel format (the databook: the format of the texels)
inline uint32_t border_texel(const TexFmt& f, const float* c) {
    auto q = [&](uint32_t i, uint32_t max) { return static_cast<uint32_t>(fm::iround(fm::clamp(c[i], 0.0f, 1.0f) * static_cast<float>(max))); };
    if (f.cmd == kTexArgb4444) return q(3, 15) << 12 | q(0, 15) << 8 | q(1, 15) << 4 | q(2, 15);
    if (f.cmd == kTexArgb1555) return q(3, 1) << 15 | q(0, 31) << 10 | q(1, 31) << 5 | q(2, 31);
    return q(3, 255) << 24 | q(0, 255) << 16 | q(1, 255) << 8 | q(2, 255);
}

// --- per-pixel operations ---
// Z compare of CMD_SET in the order of PipeCompare: never, <, =, <=, >, !=, >=, always (Zs against Zzb)
inline uint32_t zcmp(abi::PipeCompare f) {
    static constexpr uint8_t kMap[8] = {0, 4, 2, 6, 1, 5, 3, 7};
    return uint32_t{kMap[static_cast<uint32_t>(f) & 7u]} << 20;
}

// The texture environment as a drawing command and blend mode; alpha_tex: the alpha after lighting is the one GL has
struct Stage {
    uint32_t cmd = kDoGouraud, blend = kBlendModulate;
    bool lit = false, tex = false, alpha_tex = false;
};
inline bool stage(const Env& v, Stage& out) {
    const Env::Rgb c = v.color();
    const Env::A a = v.alpha_op();
    out = Stage{};
    out.tex = true;
    if (c == Env::kRgbPrev && a == Env::kAPrev) return out.tex = false, true;
    if (a != Env::kAPrev && a != (c == Env::kRgbTex ? Env::kATex : Env::kAModulate)) return false;
    out.alpha_tex = a != Env::kAPrev;
    switch (c) {
    case Env::kRgbTex: out.cmd = kDoUnlit; return true;
    case Env::kRgbModulate: out.cmd = kDoLit, out.lit = true, out.blend = kBlendModulate; return true;
    case Env::kRgbAdd: out.cmd = kDoLit, out.lit = true, out.blend = kBlendReflect; return true;
    default: return false;
    }
}

} // namespace fb::virge
