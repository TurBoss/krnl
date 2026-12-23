// NVIDIA Fermi (SM20) shader compiler: vendor-neutral shader IR to SPH + machine code
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/ir.h"
#include "core/vec.h"
#include "drivers/nv-common/img_fmt.h"
#include <stdint.h>

namespace fb::nvf {

// Driver contract:
//  - code = 20 SPH words followed by instructions; upload as one block at a 0x40 aligned SP_START_ID,
//    SP_GPR_ALLOC = gprs. local_bytes > 0 needs the TLS window (l[] per thread, already in the SPH).
//  - IR constant buffer binding b is hardware c[b + 1]; c[0] is the driver buffer:
//      0x00 vec4 (rt_width, rt_height, 1 / rt_width, 1 / rt_height)
//      0x10 vec4 (fragcoord_y_scale, fragcoord_y_offset, pointcoord_t_scale, pointcoord_t_offset)
//    FP kFragCoord.y and kPointCoord.y (t) are transformed with these.
//  - IR sampler unit u uses TIC index and TSC index unit_map[u] (u without a map).
//  - Varyings by semantic: sm20_attr_addr(). FP colour output n goes to render target n.
//  - Compute: code has no SPH (CP_START_ID at the first instruction, as Mesa nvc0), shared_bytes of s[] per
//    block, block size = Module::local_size.
//  - Every stage: storage buffer b reads c[0][kSm20BufInfo + 16 b]: u64 address, u32 bytes accessible (the size
//    rounded down to whole dwords); accesses outside are dropped, loads give 0.
//  - Images: image k is the k-th IR unit of Sm20Program::img_units, the bound level in its block-linear layout
//    (VM view), with c[0][kSm20ImgInfo + 64 k] holding u32 words: 0 width, 1 height, 2 layers (3D: depth),
//    3 layer stride >> 8, 4 first z (2D slice of a 3D level), 5 tz (log2 slices per block), 6 rows of the level
//    aligned to its block height, 7 ty (log2 GOB rows per block), 8/9 address of the level and first layer,
//    10 bytes per block row, 11 bytes per layer (3D: per row of z blocks), 12 9 + ty, 13 9 + ty + tz.
//    Without Sm20Options::img_global image k is surface slot k (IMAGE(k)) with width in texels, the rt format and
//    tile mode of the level (Z tiling masked off); a level with a 3D layout is bound as the 2D surface of its z
//    blocks side by side (Mesa nvc0_validate_suf), arrays and cubes from their first layer. With img_global the
//    shader addresses the texels itself from words 7..13 and converts both ways. Texels convert per
//    Sm20Options::images; accesses outside the level are dropped in the shader (loads give 0, the components the
//    format lacks 0 and alpha 1, atomics 0). Buffer images (TexTarget::kBuffer) always take the global path:
//    word 0 texels, 8/9 the address of texel 0 (linear, aligned to the texel size), no surface slot.
//  - Sampler units of buffer textures: TIC ONE_D_BUFFER, texel fetches at level zero.
inline constexpr uint32_t kSm20BufInfo = 0x20, kSm20MaxBufs = 16; // after the 0x20 bytes above, up to 0x120
inline constexpr uint32_t kSm20ImgInfo = 0x120, kSm20ImgInfoStride = 0x40, kSm20MaxImages = 8; // up to 0x320
inline constexpr uint32_t kSm20AuxBytes = kSm20ImgInfo + kSm20ImgInfoStride * kSm20MaxImages;
// l[] per thread: Mesa nvc0_screen_resize_tls_area refuses (l[] * 32 + call stack) per warp of 1 MiB or more
inline constexpr uint32_t kSm20LocalMax = (0x100000 - 0x200) / 32 & ~0xfu;

// Bound storage image of an IR image unit: texel layout (bits[0] 0: unbound, loads give 0, stores and atomics are
// dropped) and whether its level has a 3D layout (a 3D image or a 2D slice of one)
struct Sm20Image {
    nv::ImgFmt fmt;
    bool l3d = false;
    bool operator==(const Sm20Image&) const = default;
};

struct Sm20Options {
    uint32_t max_gprs = 63;          // R0..R62 (R63 is RZ); raised to cover the FP output registers
    uint32_t max_local_bytes = 2048; // l[] per thread available in the driver's TLS
    bool flatshade = false;          // smooth FP kColor inputs use flat interpolation (glShadeModel)
    bool color0_broadcast = false;   // SPH writes colour 0 to all render targets (gl_FragColor)
    const uint8_t* unit_map = nullptr; // IR sampler unit -> TIC / TSC index (32 entries), nullptr: the same
    const Sm20Image* images = nullptr; // per IR image unit (32 entries), needed by modules with images
    bool img_global = false;           // images through global memory instead of the surface slots
    uint8_t sm = 20;                   // 30 / 35: operand order and locks of Kepler (nv-kepler/cg/kep_cg.h)
};

struct Sm20Program {
    gpu::Vec<uint32_t> code;   // SPH followed by instructions
    uint32_t gprs = 0;         // SP_GPR_ALLOC (>= 4)
    uint32_t local_bytes = 0;  // temp arrays + spills per thread, 16 byte aligned
    uint32_t cbuf_mask = 0;    // hardware c[] banks read (bit 0 = driver c[0])
    uint32_t tex_mask = 0;     // TIC / TSC indices used
    uint32_t attr_mask = 0;    // VP: generic attribute locations read (VERTEX_ATTRIB_FORMAT(n))
    uint8_t clip_mask = 0;     // VP: clip distances written
    uint8_t color_mask = 0;    // FP: render targets written
    bool kills = false;        // FP: discard (SPH kill flag set)
    bool dual_source = false;  // FP: writes the second colour, in the registers of render target 1
    bool writes_depth = false; // FP: depth output (SPH flag set; deactivate ZCULL as Mesa does)
    bool early_depth = false;  // FP: tests before the shader (API_MANDATED_EARLY_Z), its depth output dropped
    bool point_size = false;   // VP: writes point size
    uint32_t out_words[8] = {}; // VP: output words written, bit a / 4 of the attribute address a (sm20_attr_addr)
    bool vertex_id = false, instance_id = false; // VP: system value inputs
    uint32_t shared_bytes = 0; // CP: s[] per block
    uint32_t sbuf_mask = 0;    // storage buffer bindings accessed (buffer info in c[0])
    uint32_t img_units = 0;    // IR image units accessed, at most kSm20MaxImages
    bool mem_access = false;   // storage buffer or image access (SPH DoesLoadOrStore)
    bool stores = false;       // storage buffer or image stores and atomics (SPH DoesGlobalStore)
    bool barriers = false;     // CP: BAR.SYNC
    uint32_t insns = 0;        // instructions
    uint32_t spills = 0;       // spilled values
};

// Compiles a module that passed gpu::shader::validate(); on failure *err describes the reason.
bool sm20_compile(const gpu::shader::Module& m, const Sm20Options& o, Sm20Program& p, const char** err);

// Attribute address (bytes in a[]) of component 0 of a VP input / VP output / FP input; ~0u if not mappable.
uint32_t sm20_attr_addr(gpu::shader::Stage stage, bool output, gpu::shader::Sem sem, uint8_t index);

} // namespace fb::nvf
