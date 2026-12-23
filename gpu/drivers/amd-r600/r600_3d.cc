// amd-r600: r600_3d
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "r600_internal.h"

namespace fb::r600 {


uint32_t r600_map_tex_fmt(uint8_t fmt) {
    switch (fmt) {
        case 1u: return kFmt5_6_5;
        case 2u: return kFmt4_4_4_4;
        case 3u: return kFmt1_5_5_5;
        default: return kFmt8_8_8_8;
    }
}

void r600_emit_static_init(R600Dev* d) {
    if (d->pipeline_inited) return;
    r600_init_base_shaders(d);

    auto emit = [d](uint32_t dw) { r600_ring_emit(d, dw); };
    // SQ resource partitioning differs between R600 (TeraScale 1a) and R700 (TeraScale 1b)
    if (d->gen == R600Gen::kR700) {
        // R700: VC_ENABLE | DX9_CONSTS | ALU_INST_PREFER_VECTOR
        pm4_set_config_reg(emit, kCfgSqConfig, (1u << 0) | (1u << 2) | (1u << 3) | (3u << 24));
        pm4_set_config_reg(emit, kCfgSqGprResMgmt1, (124u << 0) | (60u << 16) | (4u << 28));
        pm4_set_config_reg(emit, kCfgSqGprResMgmt2, 0u);
        pm4_set_config_reg(emit, kCfgSqThreadResMgmt, (128u << 0) | (64u << 8));
        pm4_set_config_reg(emit, kCfgSqStackResMgmt1, (64u << 0) | (64u << 16));
        pm4_set_config_reg(emit, kCfgSqStackResMgmt2, 0u);
    } else {
        // R600: DX9_CONSTS | ALU_INST_PREFER_VECTOR
        pm4_set_config_reg(emit, kCfgSqConfig, (1u << 2) | (1u << 3) | (1u << 24));
        pm4_set_config_reg(emit, kCfgSqGprResMgmt1, (120u << 0) | (60u << 16) | (4u << 28));
        pm4_set_config_reg(emit, kCfgSqGprResMgmt2, 0u);
        pm4_set_config_reg(emit, kCfgSqThreadResMgmt, (96u << 0) | (48u << 8));
        pm4_set_config_reg(emit, kCfgSqStackResMgmt1, (48u << 0) | (48u << 16));
        pm4_set_config_reg(emit, kCfgSqStackResMgmt2, 0u);
    }
    pm4_set_config_reg(emit, kCfgSpiConfigCntl, 0u);

    // Pre-transformed screen-space coordinates: disable viewport transform & clip bypass
    pm4_set_context_reg(emit, kCtxPaClClipCntl, (1u << 16) | (1u << 22)); // CLIP_DISABLE | DX_CLIP_SPACE_DEF
    pm4_set_context_reg(emit, kCtxPaSuScModeCntl, (1u << 11));           // FACE=CCW, no culling
    pm4_set_context_reg(emit, kCtxPaClVteCntl, 0u);                      // Screen-space XYZW direct
    pm4_set_context_reg(emit, kCtxPaSuVtxCntl, (1u << 0) | (1u << 5));   // PIX_CENTER=OGL, QUANT_MODE=1/256
    pm4_set_context_reg(emit, kCtxPaScWindowOffset, 0u);
    pm4_set_context_reg(emit, kCtxPaScVportZmin0, f2u(0.0f));
    pm4_set_context_reg(emit, kCtxPaScVportZmax0, f2u(1.0f));
    pm4_set_context_reg(emit, kCtxPaClVportXscale0, f2u(1.0f));
    pm4_set_context_reg(emit, kCtxPaClVportXoffset0, f2u(0.0f));
    pm4_set_context_reg(emit, kCtxPaClVportYscale0, f2u(1.0f));
    pm4_set_context_reg(emit, kCtxPaClVportYoffset0, f2u(0.0f));
    pm4_set_context_reg(emit, kCtxPaClVportZscale0, f2u(1.0f));
    pm4_set_context_reg(emit, kCtxPaClVportZoffset0, f2u(0.0f));
    pm4_set_context_reg(emit, kCtxVgtMaxVtxIndx, 0xFFFFFFFFu);
    pm4_set_context_reg(emit, kCtxVgtMinVtxIndx, 0u);

    // SPI VS -> PS wiring (4 params: COLOR=0, SPEC=1, UV0=2, UV1=3)
    pm4_set_context_reg(emit, kCtxSpiVsOutConfig, (3u << 1)); // VS_EXPORT_COUNT = 3 (4 params)
    pm4_set_context_reg(emit, kCtxSpiVsOutId0, (0u << 0) | (1u << 8) | (2u << 16) | (3u << 24));
    for (uint32_t i = 0; i < 4u; ++i) {
        pm4_set_context_reg(emit, kCtxSpiPsInputCntl0 + i * 4u, i & 0xFFu);
    }
    pm4_set_context_reg(emit, kCtxSpiPsInControl0, (4u << 0) | (1u << 8)); // NUM_INTERP=4, PERSP_GRADIENT_ENA
    pm4_set_context_reg(emit, kCtxSpiPsInControl1, 0u);
    pm4_set_context_reg(emit, kCtxSpiInputZ, 0u);

    // VS program (constant pass-through VS)
    const uint64_t vs_mc = d->vram_mc_base + d->shader_vram_off + kShVsPass;
    pm4_set_context_reg(emit, kCtxSqPgmStartVs, static_cast<uint32_t>(vs_mc >> 8));
    pm4_set_context_reg(emit, kCtxSqPgmResourcesVs, (8u << 0) | (2u << 8)); // 8 GPRs, 2 stack entries
    pm4_set_context_reg(emit, kCtxSqPgmExportsPs, (1u << 1));               // 1 color export

    d->pipeline_inited = true;
}

void r600_emit_cb_surface(R600Dev* d, uint32_t dst_vram_off, uint32_t pitch_px, uint32_t height_px) {
    auto emit = [d](uint32_t dw) { r600_ring_emit(d, dw); };
    const uint64_t cb_mc = d->vram_mc_base + dst_vram_off;
    const uint32_t pitch_tile = ((pitch_px + 7u) >> 3);
    const uint32_t slice_tile = (pitch_tile * ((height_px + 7u) >> 3));
    const uint32_t cb_size = ((pitch_tile > 0u ? pitch_tile - 1u : 0u) & 0x3FFu) |
                             (((slice_tile > 0u ? slice_tile - 1u : 0u) & 0xFFFFFu) << 10);
    // CB_COLOR0_INFO: FORMAT=COLOR_8_8_8_8(26), ARRAY_MODE=LINEAR_GENERAL(0), COMP_SWAP=ALT(1 for BGRA), SOURCE_FORMAT=1
    const uint32_t cb_info = (kFmt8_8_8_8 << 2) | (1u << 12) | (1u << 27);

    pm4_set_context_reg(emit, kCtxCbColor0Base, static_cast<uint32_t>(cb_mc >> 8));
    pm4_set_context_reg(emit, kCtxCbColor0Size, cb_size);
    pm4_set_context_reg(emit, kCtxCbColor0View, 0u);
    pm4_set_context_reg(emit, kCtxCbColor0Info, cb_info);
    pm4_set_context_reg(emit, kCtxCbColor0Tile, 0u);
    pm4_set_context_reg(emit, kCtxCbColor0Frag, 0u);
    pm4_set_context_reg(emit, kCtxCbColor0Mask, 0u);
}

void r600_emit_tex_unit(R600Dev* d, uint32_t unit, uint32_t tex_vram_off,
                        uint32_t tex_w, uint32_t tex_h, bool linear,
                        bool clamp_u, bool clamp_v, bool mirror_u, bool mirror_v, bool mipmap) {
    auto emit = [d](uint32_t dw) { r600_ring_emit(d, dw); };
    const uint8_t fmt = d->tex_fmt[unit & 1u];
    const uint32_t r600_fmt = r600_map_tex_fmt(fmt);
    const uint32_t pitch_tile = ((tex_w + 7u) >> 3);
    const uint64_t tex_mc = d->vram_mc_base + tex_vram_off;
    const uint32_t max_mip = (mipmap && d->tex_mips[unit & 1u] > 1u)
                                 ? static_cast<uint32_t>(d->tex_mips[unit & 1u] - 1u) : 0u;
    const uint64_t mip_mc = (max_mip > 0u && d->tex_mip_off[unit & 1u][0] != 0u)
                                ? (d->vram_mc_base + d->tex_mip_off[unit & 1u][0]) : tex_mc;

    // SQ_TEX_RESOURCE_WORD0..6
    uint32_t res[7]{};
    res[0] = (2u << 0) | // DIM = 2D
             (((pitch_tile > 0u ? pitch_tile - 1u : 0u) & 0x7FFu) << 8) |
             (((tex_w - 1u) & 0x1FFFu) << 19);
    res[1] = ((tex_h - 1u) & 0x1FFFu) | ((r600_fmt & 0x3Fu) << 26);
    res[2] = static_cast<uint32_t>(tex_mc >> 8);
    res[3] = static_cast<uint32_t>(mip_mc >> 8);
    // BGRA swizzle: X=2(B), Y=1(G), Z=0(R), W=3(A) for 8_8_8_8, else RGBA (0,1,2,3)
    const uint32_t sw = (fmt == 0u)
                            ? ((2u << 16) | (1u << 19) | (0u << 22) | (3u << 25))
                            : ((0u << 16) | (1u << 19) | (2u << 22) | (3u << 25));
    res[4] = sw | (max_mip << 28); // LAST_LEVEL
    res[5] = 0u;
    res[6] = (2u << 30); // TYPE = SQ_TEX_VTX_VALID_TEXTURE

    // PS texture resources start at offset 0 (7 dwords per resource)
    pm4_set_resource(emit, unit * 7u, res);

    // SQ_TEX_SAMPLER_WORD0..2
    auto clamp_mode = [](bool clamp, bool mirror) -> uint32_t {
        if (clamp) return 2u;  // SQ_TEX_CLAMP_LAST_TEXEL
        if (mirror) return 1u; // SQ_TEX_MIRROR
        return 0u;             // SQ_TEX_WRAP
    };
    const uint32_t filt = linear ? 1u : 0u; // POINT=0, LINEAR=1
    const uint32_t mip_filt = mipmap ? (linear ? 2u : 1u) : 0u;
    uint32_t samp[3]{};
    samp[0] = (clamp_mode(clamp_u, mirror_u) << 0) |
              (clamp_mode(clamp_v, mirror_v) << 3) |
              (0u << 6) |
              (filt << 9) | (filt << 12) | (mip_filt << 16);
    samp[1] = (max_mip << 12); // MAX_LOD
    samp[2] = 0u;
    pm4_set_sampler(emit, unit * 3u, samp);
}

void r600_emit_vb_resource(R600Dev* d, uint64_t vb_mc, uint32_t vb_bytes, uint32_t stride) {
    auto emit = [d](uint32_t dw) { r600_ring_emit(d, dw); };
    uint32_t vtx[7]{};
    vtx[0] = static_cast<uint32_t>(vb_mc & 0xFFFFFFFFu);
    vtx[1] = (vb_bytes > 0u) ? (vb_bytes - 1u) : 0u;
    vtx[2] = static_cast<uint32_t>((vb_mc >> 32) & 0xFFu) | ((stride & 0x7FFu) << 8);
    vtx[3] = 0u;
    vtx[4] = 0u;
    vtx[5] = 0u;
    vtx[6] = (3u << 30); // TYPE = SQ_TEX_VTX_VALID_BUFFER
    // VS fetch resource 0 is at slot 160 (160 * 7 dwords)
    pm4_set_resource(emit, 160u * 7u, vtx);
}

void r600_emit_draw(R600Dev* d, uint32_t prim_type, uint32_t num_verts) {
    auto emit = [d](uint32_t dw) { r600_ring_emit(d, dw); };
    pm4_set_config_reg(emit, kCfgVgtPrimitiveType, prim_type);
    emit(pm4_type3(kPm4NumInstances, 1u));
    emit(1u);
    emit(pm4_type3(kPm4DrawIndexAuto, 2u));
    emit(num_verts);
    emit(2u); // DI_SRC_SEL_AUTO_INDEX
}

// --- 2D Acceleration via R600 3D-Blitter Quads ---
bool r600_hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                       uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    auto* d = reinterpret_cast<R600Dev*>(self);
    if (!d->ring_ready || w == 0u || h == 0u || pitch_px == 0u) return false;
    if (dst_vram_off >= d->base.vram_bytes) return false;

    // 3 vertices for VGT_PRIM_RECT_LIST (x0,y0), (x1,y0), (x0,y1), 24 bytes each
    volatile uint32_t* vb = nullptr;
    const uint64_t vb_mc = r600_alloc_vb(d, 3u * 24u, &vb);
    const float fx0 = static_cast<float>(x), fy0 = static_cast<float>(y);
    const float fx1 = static_cast<float>(x + w), fy1 = static_cast<float>(y + h);
    const float px[3] = {fx0, fx1, fx0};
    const float py[3] = {fy0, fy0, fy1};
    for (uint32_t i = 0; i < 3u; ++i) {
        vb[i * 6u + 0u] = abi::cpu_to_le32(f2u(px[i]));
        vb[i * 6u + 1u] = abi::cpu_to_le32(f2u(py[i]));
        vb[i * 6u + 2u] = abi::cpu_to_le32(f2u(0.0f));
        vb[i * 6u + 3u] = abi::cpu_to_le32(f2u(1.0f));
        vb[i * 6u + 4u] = abi::cpu_to_le32(rgb | 0xFF000000u);
        vb[i * 6u + 5u] = 0u;
    }

    if (!r600_ring_wait_space(d, 256u)) return false;
    r600_emit_static_init(d);
    auto emit = [d](uint32_t dw) { r600_ring_emit(d, dw); };

    const uint32_t fb_h = (y + h > d->base.height) ? (y + h) : d->base.height;
    r600_emit_cb_surface(d, dst_vram_off, pitch_px, fb_h);
    pm4_set_context_reg(emit, kCtxCbTargetMask, 0xFu);
    pm4_set_context_reg(emit, kCtxCbShaderMask, 0xFu);
    pm4_set_context_reg(emit, kCtxCbColorControl, 0xCCu << 16);
    pm4_set_context_reg(emit, kCtxDbDepthControl, 0u);
    pm4_set_context_reg(emit, kCtxSxAlphaTestControl, 0u);

    const uint32_t tl = (1u << 31);
    const uint32_t br = (pitch_px & 0x3FFFu) | ((fb_h & 0x3FFFu) << 16);
    pm4_set_context_reg(emit, kCtxPaScWindowScissorTl, tl);
    pm4_set_context_reg(emit, kCtxPaScWindowScissorBr, br);
    pm4_set_context_reg(emit, kCtxPaScGenericScissorTl, tl);
    pm4_set_context_reg(emit, kCtxPaScGenericScissorBr, br);
    pm4_set_context_reg(emit, kCtxPaScVportScissor0Tl, tl);
    pm4_set_context_reg(emit, kCtxPaScVportScissor0Br, br);

    const uint32_t col_c[4] = {
        f2u(static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f),
        f2u(static_cast<float>((rgb >> 8)  & 0xFFu) / 255.0f),
        f2u(static_cast<float>((rgb >> 0)  & 0xFFu) / 255.0f),
        f2u(1.0f),
    };
    pm4_set_alu_const(emit, kAluConstPs0, col_c, 4u);

    const uint64_t fs_mc = d->vram_mc_base + d->shader_vram_off + kShFsGouraud;
    const uint64_t ps_mc = d->vram_mc_base + d->shader_vram_off + kShPsSolid;
    pm4_set_context_reg(emit, kCtxSqPgmStartFs, static_cast<uint32_t>(fs_mc >> 8));
    pm4_set_context_reg(emit, kCtxSqPgmStartPs, static_cast<uint32_t>(ps_mc >> 8));
    pm4_set_context_reg(emit, kCtxSqPgmResourcesPs, (4u << 0) | (1u << 8));
    r600_emit_vb_resource(d, vb_mc, 3u * 24u, 24u);

    r600_emit_draw(d, kVgtPrimRectList, 3u);
    pm4_surface_sync(emit, kCoherCbActionEna | kCoherCb0DestBaseEna,
                     static_cast<uint32_t>((static_cast<uint64_t>(pitch_px) * fb_h * 4u + 255u) >> 8),
                     static_cast<uint32_t>((d->vram_mc_base + dst_vram_off) >> 8));
    r600_ring_commit(d);
    return true;
}

} // namespace fb::r600
