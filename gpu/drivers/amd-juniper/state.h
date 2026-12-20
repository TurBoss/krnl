// Juniper graphics state. Register fields and static SQ budgets from
// xf86-video-ati 22.0.0 evergreen_reg_auto.h and evergreen_accel.c.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

namespace fb::juniper {

// One 64x64 linear RGBA8 attachment, pretransformed vertex coordinates.
// The caller supplies a 256-byte-aligned MC address and programs the shaders.
template<class Cmd>
void triangle_state(Cmd& c, uint64_t color_mc) {
    constexpr uint32_t one = 0x3f800000;
    constexpr uint32_t side = 64;

    // Share GPRs between active stages for programmable draws (Mesa r600,
    // evergreen_state.c). Keep the fixed partition for bring-up and fixed GL.
    const bool dynamic = c.d.pipe_draw != nullptr;
    // Allocation for Juniper. Enable the vertex cache and source C
    // exports, with priorities PS 0, VS 1, GS 2, ES 3.

    c.set(0x8c00, 3u | (1u << 26) | (2u << 28) | (3u << 30));
    c.set(0x8c04, (dynamic ? 0 : 93 | (46 << 16)) | (4 << 28)); // PS, VS, clause temps
    c.set(0x8c08, dynamic ? 0 : 31 | (31 << 16)); // GS, ES
    c.set(0x8c0c, dynamic ? 0 : 23 | (23 << 16)); // HS, LS
    c.set(0x8c10, 0);
    c.set(0x8c14, 0);
    c.set(0x8d8c, dynamic ? 1 << 8 : 0);
    c.set(0x8c18, 128 | (20 << 8) | (20 << 16) | (20 << 24)); // threads
    c.set(0x8c1c, 20 | (20 << 8));
    for (uint32_t i = 0; i < 3; ++i) c.set(0x8c20 + i * 4, 85 | (85 << 16)); // stack entries
    c.set(0x8e2c, 0x10001000); // SQ_LDS_RESOURCE_MGMT
    c.set(0x288ec, 0); // SQ_LDS_ALLOC_PS
    c.set(0x28838, dynamic ? 0x3def7bde : 0); // SQ_DYN_GPR_RESOURCE_LIMIT_1
    c.set(0x3cff0, 0); // SQ_VTX_BASE_VTX_LOC
    c.set(0x3cff4, 0); // SQ_VTX_START_INST_LOC

    // Disable depth/stencil, HiZ, alpha-to-coverage and alpha test.
    c.set(0x28000, 0x60); // DB_RENDER_CONTROL, disable both compression paths
    c.set(0x28004, 0);
    c.set(0x28008, 0);
    c.set(0x2800c, 0x2a); // DB_RENDER_OVERRIDE
    c.set(0x28010, 0);
    c.set(0x28040, 0); // DB_Z_INFO
    c.set(0x28044, 0); // DB_STENCIL_INFO
    c.set(0x28800, 0); // DB_DEPTH_CONTROL
    c.set(0x2880c, 1 << 4); // DB_SHADER_CONTROL, early then late Z, single export
    c.set(0x28b70, 0xaa00); // DB_ALPHA_TO_MASK
    c.set(0x28350, 0); // SX_MISC
    c.set(0x28410, 0); // SX_ALPHA_TEST_CONTROL

    // All three scissor stages and viewport zero use the same exclusive end.
    constexpr uint32_t br = side | (side << 16);
    c.set(0x28030, 0); // PA_SC_SCREEN_SCISSOR_TL
    c.set(0x28034, br);
    c.set(0x28200, 0); // PA_SC_WINDOW_OFFSET
    c.set(0x28204, 0x80000000); // PA_SC_WINDOW_SCISSOR_TL
    c.set(0x28208, br);
    c.set(0x2820c, 0xffff); // accept every clip rectangle combination
    c.set(0x28230, 0xaaaaaaaa); // PA_SC_EDGERULE
    c.set(0x28234, 0); // PA_SU_HARDWARE_SCREEN_OFFSET
    c.set(0x28240, 0x80000000); // PA_SC_GENERIC_SCISSOR_TL
    c.set(0x28244, br);
    c.set(0x28250, 0x80000000); // PA_SC_VPORT_SCISSOR_0_TL
    c.set(0x28254, br);
    c.set(0x282d0, 0); // PA_SC_VPORT_ZMIN_0
    c.set(0x282d4, one);
    c.set(0x28810, 1 << 16); // PA_CL_CLIP_CNTL, disable homogeneous clipping
    c.set(0x28814, 4); // PA_SU_SC_MODE_CNTL, no culling
    c.set(0x28818, 1 << 8); // PA_CL_VTE_CNTL, XY in pixels, no viewport transform
    c.set(0x2881c, 0); // PA_CL_VS_OUT_CNTL
    c.set(0x28820, 0); // PA_CL_NANINF_CNTL
    c.set(0x28a48, 0); // PA_SC_MODE_CNTL_0
    c.set(0x28a4c, 0);
    c.set(0x28c04, 0); // PA_SC_AA_CONFIG
    c.set(0x28c08, 5); // PA_SU_VTX_CNTL, half-pixel centers, round to even
    for (uint32_t i = 0; i < 4; ++i) c.set(0x28c0c + i * 4, one); // guard bands
    c.set(0x28c3c, 0xffffffff); // PA_SC_AA_MASK

    c.set(0x28400, 0xffffff); // VGT_MAX_VTX_INDX
    c.set(0x28404, 0); // VGT_MIN_VTX_INDX
    c.set(0x28408, 0); // VGT_INDX_OFFSET
    c.set(0x28a10, 0); // VGT_OUTPUT_PATH_CNTL
    c.set(0x28a40, 0); // VGT_GS_MODE
    c.set(0x28a84, 0); // VGT_PRIMITIVEID_EN
    c.set(0x28a94, 0); // VGT_MULTI_PRIM_IB_RESET_EN
    c.set(0x28aa0, 0); // VGT_INSTANCE_STEP_RATE_0
    c.set(0x28aa4, 0);
    c.set(0x28ab4, 0); // VGT_REUSE_OFF
    c.set(0x28ab8, 0); // VGT_VTX_CNT_EN
    c.set(0x28b54, 0); // VGT_SHADER_STAGES_EN
    c.set(0x28b94, 0); // VGT_STRMOUT_CONFIG
    c.set(0x28b98, 0);

    // One MRT, all four channels, no blend or compression. Pitch and slice
    // are in groups of eight pixels and 64 pixels respectively, minus one.
    const uint32_t base = static_cast<uint32_t>(color_mc >> 8);
    c.set(0x28c60, base); // CB_COLOR0_BASE
    c.set(0x28c64, side / 8 - 1);
    c.set(0x28c68, side * side / 64 - 1);
    c.set(0x28c6c, 0); // CB_COLOR0_VIEW
    c.set(0x28c70, (0x1a << 2) | (1 << 8) | (1 << 19) | (3 << 27)); // linear aligned, UNORM, 2D
    c.set(0x28c74, 1 << 4); // CB_COLOR0_ATTRIB, non-display tiling order
    c.set(0x28c78, (side - 1) | ((side - 1) << 16));
    c.set(0x28c7c, base); // unused CMASK and FMASK point inside the allocation
    c.set(0x28c84, base);
    c.set(0x28238, 0xf); // CB_TARGET_MASK
    c.set(0x2823c, 0xf); // CB_SHADER_MASK
    c.set(0x28780, 0); // CB_BLEND0_CONTROL
    c.set(0x28808, (0xcc << 16) | (1 << 4)); // CB_COLOR_CONTROL, copy source
}

} // namespace fb::juniper
