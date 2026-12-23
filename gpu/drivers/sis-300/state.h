// sis-300: fixed-function state of the pipe commands as SiS 300 and 6326 register values
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/sis-300/sis300.h"

namespace fb::sis300 {

constexpr uint32_t bit(auto e) { return 1u << static_cast<uint32_t>(e); }
inline uint32_t fbits(float f) { return fm::bits(f); }

// Levels of a texture, each 32 byte aligned: rows at their bytes on the 300 (pitch as mantissa and shift), at the
// next power of two on the 6326 (pitch as exponent)
struct Layout {
    uint32_t cpp = 0, levels = 0;
    uint32_t off[kTexLevels + 1] = {}, pitch[kTexLevels] = {};
    bool init(Gen g, PipeFmt fmt, uint32_t w, uint32_t h, uint32_t levels);
};
uint32_t tex_pitch_300(uint32_t pitch); // mantissa | shift << 9, 0: none
uint32_t tex_max_log2(Gen g);

uint32_t texel_format(Gen g, PipeFmt fmt); // TextureSet format, 0: none
inline bool tex_alpha(PipeFmt f) { return f != PipeFmt::kB5G6R5Unorm && f != PipeFmt::kB2G3R3Unorm; }
bool target_format(PipeFmt fmt, uint32_t& dst, uint32_t& cpp);
uint32_t pack_pixel(PipeFmt fmt, const float* rgba);
// Origin and pitch of a linear surface or a texture level in the driver's layout, inside what the engines reach
bool surface_at(const SisDev* d, const pipe::Surface& s, uint32_t& off, uint32_t& pitch);

// Texture environment of one stage on the 300 as the DRI1 combiner constants: false for modes they do not cover
struct Stage300 {
    uint32_t color = 0, alpha = 0;
    bool factor = false;    // the environment colour is used
    bool alpha_one = false; // the vertex alpha has to be one
};
// has_alpha: the texture format has alpha
bool env_300(const abi::PipeTexEnv& e, uint32_t unit, uint32_t stage, bool first, bool has_alpha, Stage300& out);
// The 6326 TextureBlend modes
bool env_6326(const abi::PipeTexEnv& e, uint32_t unit, bool has_alpha, uint32_t& blend, bool& alpha_one);

// Blend factor codes, ~0u: the engine has none (the 6326 has no source colour factors for the source)
uint32_t blend_src(Gen g, abi::PipeBlendFactor f);
uint32_t blend_dst(Gen g, abi::PipeBlendFactor f);
uint32_t blend_src_mask(Gen g);
uint32_t blend_dst_mask(Gen g);

// The registers for st; modes the hardware does not have are reported to mode_missing and drawn with the closest
// one. False: the state cannot be drawn (pipe_reason set). none: nothing is drawn (empty scissor).
bool build_300(SisDev* d, const pipe::State& st, Draw300& c, bool& none);
bool build_6326(SisDev* d, const pipe::State& st, Draw6326& c, bool& none);

// The combiner constants of the DRI1 driver (sis_reg.h STAGE0/STAGE1), [stage][kind]
enum CombineKind : uint32_t { kMCf, kMCs, kMCfCs, kMDecal, kMBlend, kMAf, kMAs, kMAfAs, kMABlend, kMKinds };
extern const uint32_t kCombine300[2][kMKinds];

} // namespace fb::sis300
