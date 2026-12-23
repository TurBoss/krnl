// NVIDIA Kepler (SM30 / SM35) shader compiler: vendor-neutral shader IR to SPH + scheduled machine code
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-fermi/cg/sm20_cg.h"

namespace fb::kep {

// Driver contract: the SM20 one (nv-fermi/cg/sm20_cg.h) holds for c[0], c[b + 1], varyings, storage buffers, image
// info, l[] and s[], with these differences:
//  - c[0] layout: 0x00 and 0x10 as SM20, texture handles at kKepTexHandles (0x20, Mesa NVC0_CB_AUX_TEX_INFO), then
//    storage buffer info at kKepBufInfo and image info at kKepImgInfo in the SM20 formats; c[0] needs kKepAuxBytes.
//  - sm (Chip::sm) 30: GK104, GK106, GK107; 35: GK110, GK110B, GK208, GK208B. Both use at most 63 GPRs.
//  - code = 20 SPH words (none for compute, SPH as SM20: cla097sph.h is the same for Kepler), then groups of 0x40 bytes: one scheduling word and 7 instructions. The
//    first instruction has to sit on a 0x80 byte boundary of the code segment, so SP_START_ID = 0x30 modulo 0x80 and
//    compute programs start 0x80 aligned (Mesa nvc0_program_alloc_code). Branches are relative, the code can move.
//  - Texture unit k (IR sampler unit through Sm20Options::unit_map, bit k of tex_mask) reads its handle from
//    c[0][kKepTexHandles + 4 k]: TIC index in bits 0..19, TSC index in bits 20..31 (Mesa nvc0_tex.c tex_handles).
//    The driver selects c[0] with SET_BINDLESS_TEXTURE.CONSTANT_BUFFER_SLOT_SELECT = 0 in 3D and compute.
//  - Images always take the global path (Sm20Options::img_global): no surface slots, image info in c[0] only.
//  - TEXBAR is placed by the compiler; compute launches need the QMD CRS size for the reconvergence stack (Mesa
//    nve4_compute 0x800) and l[] as SM20. Sm20Program::insns counts instructions without the scheduling words.
// Handle word indices stay below 0x80: the GK110 handle fields hold 7 bits for certain (envydis gk110 tcmem)
inline constexpr uint32_t kKepTexHandles = 0x20, kKepMaxTex = 32;
inline constexpr uint32_t kKepBufInfo = kKepTexHandles + 4 * kKepMaxTex;             // 0xa0
inline constexpr uint32_t kKepImgInfo = kKepBufInfo + 16 * nvf::kSm20MaxBufs;          // 0x1a0
inline constexpr uint32_t kKepAuxBytes = kKepImgInfo + nvf::kSm20ImgInfoStride * nvf::kSm20MaxImages; // 0x3a0
static_assert(kKepBufInfo / 4 <= 0x80 && kKepAuxBytes % 16 == 0);

// Compiles a module that passed gpu::shader::validate() for sm 30 or 35; on failure *err describes the reason.
bool kep_compile(const gpu::shader::Module& m, unsigned sm, const nvf::Sm20Options& o, nvf::Sm20Program& p, const char** err);

} // namespace fb::kep
