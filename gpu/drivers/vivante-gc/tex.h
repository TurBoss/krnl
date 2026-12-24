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
constexpr uint32_t kNAddr = 0x10800; // + 0x40 * unit + 4 * level
constexpr uint32_t kNUnits = 32;
constexpr uint32_t kLevels = 14; // LOD addresses per unit
// M common_3d.xml
constexpr uint32_t kType2d = 2;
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
};
bool tex_format(const Ident& id, abi::PipeFmt f, TexFmt& out);

// Levels of a texture: each a Surf of texels, or of 4x4 blocks in rows (compressed formats), 64-byte aligned
struct TexLayout {
    TexFmt fmt;
    uint32_t halign = te::kHalignFour;
    uint32_t levels = 0;
    Surf lv[te::kLevels];
    uint64_t off[te::kLevels] = {};
    uint64_t size = 0;
};
// The driver's layout of textures it can sample; false for those it keeps linear
bool tex_layout(const Ident& id, const gpu::pipe::Texture& t, TexLayout& l);
// The layout of a single-level colour target BO bound as a texture; false where the TE cannot read it
bool target_tex_layout(const Ident& id, abi::PipeFmt fmt, const Surf& s, TexLayout& l);
// Copies rectangle (x, y, w, h) in texels of a level between the texture at img and packed rows (block rows)
void tex_rows(const TexLayout& l, uint8_t* img, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
              uint8_t* rows, bool to_img);

// The states of one unit
struct TexState {
    uint32_t config0 = 0, size = 0, log_size = 0, lod = 0, config3d = 0, config1 = 0;
    uint32_t nlod = 0;
    uint32_t addr[te::kLevels] = {};
};
// The states of binding b whose texture lies at GPU address gpu in layout l; nullptr, or why the TE cannot sample it
const char* tex_state(const Ident& id, const gpu::pipe::TexBinding& b, const TexLayout& l, uint32_t gpu, TexState& s);

} // namespace fb::viv
