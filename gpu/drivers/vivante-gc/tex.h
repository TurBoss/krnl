// Vivante GC textures: TE formats, the driver's texture layout and the sampler states of the texture engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "drivers/vivante-gc/hwdb.h"
#include "drivers/vivante-gc/tiling.h"

namespace fb::viv {

// TE states, M state_3d.xml TE_SAMPLER (before HALTI1, 12 units) and NTE_SAMPLER (HALTI1 and later, 32 units)
namespace te {
constexpr uint32_t kConfig0 = 0x2000, kSize = 0x2040, kLogSize = 0x2080, kLodConfig = 0x20c0, kConfig3d = 0x2180;
constexpr uint32_t kConfig1 = 0x21c0, kLodAddr = 0x2400, kLinearStride = 0x2c00; // LOD_ADDR: + 4 * unit + 0x40 * level
constexpr uint32_t kUnits = 12;
constexpr uint32_t kNConfig0 = 0x10000, kNSize = 0x10080, kNLogSize = 0x10100, kNLodConfig = 0x10180;
constexpr uint32_t kNLinearStride = 0x10280, kNConfig3d = 0x10300, kNConfig1 = 0x10380, kNBaseLod = 0x10700;
// NTE_SAMPLER_BASELOD (M state_3d.xml)
constexpr uint32_t kCompareEnable = 0x10000, kCompareShift = 20;
constexpr uint32_t kNAddr = 0x10800; // + 0x40 * unit + 4 * level
constexpr uint32_t kNUnits = 32;
constexpr uint32_t kLevels = 14; // LOD addresses per unit
// M common_3d.xml; CONFIG1 TEXTURE_ARRAY and SEAMLESS_CUBE_MAP (M state_3d.xml)
constexpr uint32_t kType2d = 2, kType3d = 3, kTypeCube = 5;
constexpr uint32_t kArray = 0x01000000, kSeamless = 0x02000000;
constexpr uint32_t kWrapRepeat = 0, kWrapMirror = 1, kWrapClamp = 2;
constexpr uint32_t kFilterNone = 0, kFilterNearest = 1, kFilterLinear = 2;
constexpr uint32_t kHalignFour = 0, kHalignSixteen = 1, kHalignSuper = 2;
} // namespace te

// The sampler units of a stage: fragment units from 0, vertex units from vs_base (Mesa etnaviv_screen.c:801-815)
struct TexUnits {
    uint32_t fs = 0, vs = 0, vs_base = 0, total = 0;
};
TexUnits tex_units(const Ident& id);

// TE format of a pipe format: TEXTURE_FORMAT_* in CONFIG0, or TEXTURE_FORMAT_EXT_* in CONFIG1 (CONFIG0 0)
struct TexFmt {
    uint32_t fmt = 0;
    bool ext = false, block = false, srgb = false;
    uint32_t bytes = 0; // a texel, or a 4x4 block
    uint8_t swz[4] = {0, 1, 2, 3}; // TEXTURE_SWIZZLE_* that give the pipe format's components
    bool d24 = false; // D24X8: the pipe format's depth in bits 0-23 goes to bits 8-31
};
bool tex_format(const Ident& id, abi::PipeFmt f, TexFmt& out);

// Levels of a texture, 64-byte aligned: the images of a level (cube faces, array layers, 3D slices) one after the
// other, each a Surf of texels or of 4x4 blocks in rows (compressed formats)
struct TexLayout {
    TexFmt fmt;
    uint32_t samples = 1; // above 1: one image of the samples, which the TE does not read
    uint32_t halign = te::kHalignFour;
    uint32_t levels = 0;
    uint32_t layers = 1; // images of each level; 3D: slices of level 0, which minify
    bool is3d = false;
    Surf lv[te::kLevels]; // lv[i].size is the step from one image to the next
    uint64_t off[te::kLevels] = {};
    uint64_t size = 0;
    uint32_t images(uint32_t level) const { return is3d ? (layers >> level ? layers >> level : 1) : layers; }
};
// Native layout of render targets: supertiled where the core has it, split between two pixel pipes
inline Tiling target_tiling(const Ident& id) {
    const bool super_ok = id.has(Feat::kSuperTiled);
    if (id.pixel_pipes > 1 && !id.has(Feat::kSingleBuffer)) return super_ok ? Tiling::kMultiSuperTiled : Tiling::kMultiTiled;
    return super_ok ? Tiling::kSuperTiled : Tiling::kTiled;
}
// Samples of a pixel side by side and one above the other: 2x1 and 2x2 (Mesa etnaviv_translate.h translate_samples_to_xyscale)
constexpr uint32_t ms_x(uint32_t samples) { return samples > 1 ? 2 : 1; }
constexpr uint32_t ms_y(uint32_t samples) { return samples > 2 ? 2 : 1; }
// The driver's layout of textures it can sample; false for those it keeps linear. The layout depends on the storage
// only, so that views of other targets find the same images.
bool tex_layout(const Ident& id, const gpu::pipe::Texture& t, TexLayout& l);
// The layout of a single-level colour target BO bound as a texture; false where the TE cannot read it
bool target_tex_layout(const Ident& id, abi::PipeFmt fmt, const Surf& s, TexLayout& l);
// Copies rectangle (x, y, w, h) in texels of an image of a level between the texture at img and packed rows (block rows)
void tex_rows(const TexLayout& l, uint8_t* img, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
              uint32_t h, uint8_t* rows, bool to_img);

// The states of one unit
struct TexState {
    uint32_t config0 = 0, size = 0, log_size = 0, lod = 0, config3d = 0, config1 = 0, baselod = 0;
    uint32_t nlod = 0;
    uint32_t addr[te::kLevels] = {};
};
// What the shader does for the TE on binding b (CgOptions::tex): compare before HALTI2, swizzle before HALTI0
uint32_t tex_fix(const Ident& id, const gpu::pipe::TexBinding& b);
// The states of binding b whose texture lies at GPU address gpu in layout l, with the shader doing fix (tex_fix);
// nullptr, or why the TE cannot sample it
const char* tex_state(const Ident& id, const gpu::pipe::TexBinding& b, const TexLayout& l, uint32_t gpu, uint32_t fix,
                      TexState& s);

} // namespace fb::viv
