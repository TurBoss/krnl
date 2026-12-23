// NVIDIA Tegra20/30 GR3D texture and render target layouts, sampler formats and texture descriptors
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/pipe.h"
#include "drivers/nvidia-tegra/fp/fp.h"

namespace fb::tegra::gr3d {

constexpr uint32_t kMaxTexSize = 2048, kMaxLevels = 12; // sampler limit (grate_screen.c), log2(2048) + 1 levels
constexpr uint32_t kFaceAlign = 1024;                    // cube faces and their chains (libGLESv2_tegra)

// Layouts of the driver's textures (pipe_tex_size), all levels packed after each other with the pitch the sampler
// implies (it has no pitch register): 16 byte rows for power of two textures, 64 bytes otherwise.
//   kLinear:  rows of texels (compressed: of 4x4 blocks)
//   kBlocked: the sampler's native layout (TEXTURE_DESC1 0x50): 16x16 byte tiles in bands of 16 rows; power of two
//             levels below 16 rows of 64 bytes are 8x2 byte blocks (4x4 for one byte texels)
//   kTiled:   16x16 byte tiles of the render targets and the 2D engine, not sampled (single level 2D targets)
// NPOT mipmapped 2D textures keep levels >= 1 in the space of the next power of two size (libGLESv2_tegra), the
// sampler addresses them with the pitch of the real size. Depth formats store D16 (and an S8 plane behind it).
enum class Layout : uint8_t { kLinear, kBlocked, kTiled };

struct TexLayout {
    gpu::pipe::PipeFmt fmt = gpu::pipe::PipeFmt::kNone;
    Layout layout = Layout::kLinear;
    bool cube = false, compressed = false, depth = false, stencil = false;
    bool npot_chain = false; // NPOT with mipmaps
    uint32_t width = 0, height = 0, levels = 1, layers = 1;
    uint32_t cpp = 4;        // bytes of a texel, of a 4x4 block when compressed; 2 for depth
    uint32_t hw = 0;         // sampler pixel format
    uint32_t pitch[kMaxLevels] = {};       // the sampler's and the CPU's row pitch
    uint32_t rows[kMaxLevels] = {};        // rows of texels or blocks stored, the layout's padding included
    uint32_t space[kMaxLevels] = {};       // bytes of the level in the chain
    uint32_t chain_off[kMaxLevels] = {};   // offset of the level in its chain
    uint32_t chain = 0;                    // bytes of all levels
    uint64_t color_bytes = 0;              // all layers and levels; the S8 plane follows
    uint32_t s_pitch = 0, s_rows = 0;      // S8 plane, the same layout as D16
    uint64_t bytes = 0;
    // offset of a level of a layer (cube face)
    uint64_t offset(uint32_t level, uint32_t layer) const;
    // tiles or blocks of a blocked level
    bool tiles(uint32_t level) const;
};

// Sampler and render target format of a pipe format (grate_resource.c), and how the texels are stored
struct TexFmt {
    uint32_t hw = 0;        // TGR3D pixel format
    uint32_t cpp = 0;
    bool compressed = false, depth = false;
    bool convert5551 = false; // B5G5R5A1 stored as RGBA5551 (R high, A low) by the driver
};
bool tex_format(gpu::pipe::PipeFmt f, TexFmt& out);
// Render target pixel format and the fx10 lane of each colour channel (fp::Rt::swizzle); false if not renderable.
// driver: in the driver's layout (converted 16 bit formats)
bool rt_format(gpu::pipe::PipeFmt f, bool driver, uint32_t& hw, uint8_t swizzle[4]);
// Constant channels of the stored format the sampler swizzle has to replace (kR8: G, B are 0), as fp::Key swizzles
void tex_key_swizzle(const gpu::pipe::Texture& t, uint8_t out[4]);

// Layout of a texture from its parameters and usage hints; false if the hardware cannot sample or render it
bool tex_layout(const gpu::pipe::Texture& t, TexLayout& l);
// The texture of a surface in the driver's layout (Surface::tex_width), for its layout
gpu::pipe::Texture surface_texture(const gpu::pipe::Surface& s);
// Single level depth/stencil BOs without a typed texture (pipe_zs_size): tiled D16 (+ S8)
bool zs_layout(gpu::pipe::PipeFmt fmt, uint32_t width, uint32_t height, TexLayout& l);
// Window colour buffers (color_layout): tiled 16x16, pitch of 256
constexpr uint32_t kTilingTiled = 1;

// Byte offset of byte xb of row y (of blocks) in a level
uint32_t texel_offset(const TexLayout& l, uint32_t level, uint32_t xb, uint32_t y);
// Copies rows of packed texels in and out of a level (CPU); data has w texels (blocks) per row. The S8 plane is
// plane 1 of depth/stencil formats.
void tex_rows(const TexLayout& l, uint8_t* base, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
              uint32_t h, uint8_t* data, uint32_t data_pitch, bool to_data, uint32_t plane = 0);

// One sampler unit as TEXTURE_POINTER, DESC1, DESC2 and DESC3 program it (libgrate grate_3d_set_texture_desc,
// grate_state.c emit_textures, NVIDIA libGLESv2_tegra)
struct TexDesc {
    uint64_t offset = 0;    // in the texture's memory
    uint32_t desc1 = 0, desc2 = 0, desc3 = 0;
    uint32_t desc_level = 0; // level the descriptor starts at (fp kTexDescSize)
    fp::Wrap wrap[2] = {fp::Wrap::kHw, fp::Wrap::kHw};
};
// Whether the program reads this unit with NPOT fields: then all units of the draw do (piglit gl-1.1-xor-copypixels)
bool tex_npot(const gpu::pipe::TexBinding& b, const TexLayout& l);
// False if the unit cannot be programmed (a power of two blocked level read as NPOT in an NPOT draw)
bool tex_desc(const gpu::pipe::TexBinding& b, const TexLayout& l, bool npot_draw, TexDesc& d);
// Wrap the program does for an axis, the sampler clamps then (grate_tex_wrap_emulated)
fp::Wrap tex_wrap(const gpu::pipe::TexBinding& b, uint32_t axis);

// glLogicOp result byte of src and dst; the table on fp::kLogicOpUnit holds it at (x = src, y = dst)
uint8_t logic_op(abi::PipeLogicOp op, uint8_t s, uint8_t d);
constexpr uint32_t kLogicTableSize = 256;
// The R8 texture binding of that table: nearest, clamped, one level
gpu::pipe::TexBinding logic_table_binding();

} // namespace fb::tegra::gr3d
