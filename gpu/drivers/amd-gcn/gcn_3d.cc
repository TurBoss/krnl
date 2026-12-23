// amd-gcn: gcn_3d
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gcn_drv_internal.h"

namespace fb::gcn {


uint64_t gcn_alloc_vb(GcnDev* d, uint32_t bytes, volatile uint32_t** out_cpu) {
    const uint32_t aligned = (bytes + 63u) & ~63u;
    if (d->vb_write_off + aligned > d->vb_pool_bytes) {
        gcn_wait_idle(&d->base);
        d->vb_write_off = 0u;
    }
    const uint32_t off = d->vb_write_off;
    d->vb_write_off += aligned;
    *out_cpu = reinterpret_cast<volatile uint32_t*>(d->vb_va + off);
    return d->vram_mc_base + d->vb_vram_off + off;
}

void gcn_emit_static_init(GcnDev* d) {
    if (d->pipeline_inited) return;
    if (!gcn_ring_wait_space(d, 400u)) return;
    gcn_emit_cache_sync(d, kCoherShIcActionEna | kCoherShKcActionEna |
                           kCoherTcActionEna | kCoherTcl1ActionEna);

    auto emit = [d](uint32_t dw) { gcn_ring_emit(d, dw); };
    // Set CONTEXT_CONTROL (disable shadow load/save) and initialize all 3D context regs explicitly
    emit(pm4_type3(0x28u, 2u)); // PACKET3_CONTEXT_CONTROL
    emit(0x80000000u);
    emit(0x80000000u);
    // Screen-space direct (CLIP_DISABLE | DX_CLIP_SPACE_DEF=bit 19, VTX_XY/Z_FMT; W0 is already 1/W)
    pm4_set_context_reg(emit, kCtxPaClClipCntl, (1u << 16) | (1u << 19));
    pm4_set_context_reg(emit, kCtxPaSuScModeCntl, 0u);
    pm4_set_context_reg(emit, kCtxPaClVteCntl, (1u << 8) | (1u << 9));
    // PIX_CENTER=1 (0.5), ROUND_MODE=2 (ROUND_TO_EVEN), QUANT_MODE=5 (1/256 subpixel precision)
    pm4_set_context_reg(emit, kCtxPaSuVtxCntl, (1u << 0) | (2u << 1) | (5u << 3));
    pm4_set_context_reg(emit, kCtxPaScWindowOffset, 0u);
    pm4_set_context_reg(emit, kCtxPaScVportZmin0, f2u(0.0f));
    pm4_set_context_reg(emit, kCtxPaScVportZmax0, f2u(1.0f));
    pm4_set_context_reg(emit, kCtxPaClVportXscale0, f2u(512.0f));
    pm4_set_context_reg(emit, kCtxPaClVportXoffset0, f2u(512.0f));
    pm4_set_context_reg(emit, kCtxPaClVportYscale0, f2u(384.0f));
    pm4_set_context_reg(emit, kCtxPaClVportYoffset0, f2u(384.0f));
    pm4_set_context_reg(emit, kCtxPaClVportZscale0, f2u(1.0f));
    pm4_set_context_reg(emit, kCtxPaClVportZoffset0, f2u(0.0f));
    pm4_set_context_reg(emit, kCtxVgtMaxVtxIndx, 0xFFFFFFFFu);
    pm4_set_context_reg(emit, kCtxVgtMinVtxIndx, 0u);
    pm4_set_context_reg(emit, kCtxVgtIndxOffset, 0u);

    // Enable all CUs + max wave limit for VS & PS on CIK/VI (default CU_EN=0 / WAVE_LIMIT=0 hangs!)
    if (d->gen != GcnGen::kSi) {
        pm4_set_sh_reg(emit, kShSpiPgmRsrc3Vs, 0x003FFFFFu);
        pm4_set_sh_reg(emit, kShSpiPgmRsrc3Ps, 0x003FFFFFu);
    }
    // Essential PA / SC / DB / VGT defaults
    pm4_set_context_reg(emit, kCtxVgtShaderStagesEn, 0u);
    pm4_set_context_reg(emit, kCtxVgtPrimitiveIdEn, 0u);
    pm4_set_context_reg(emit, 0x28A40u, 0u);     // VGT_GS_MODE
    pm4_set_context_reg(emit, 0x28A94u, 0u);     // VGT_MULTI_PRIM_IB_RESET_EN
    pm4_set_context_reg(emit, 0x28AA0u, 0u);     // VGT_INSTANCE_STEP_RATE_0
    pm4_set_context_reg(emit, 0x28AA4u, 0u);     // VGT_INSTANCE_STEP_RATE_1
    // IA_MULTI_VGT_PARAM PRIMGROUP_SIZE 128: a context register up to GFX8, INDEX 1 from GFX7 on
    emit(pm4_type3(kPm4SetContextReg, 2u));
    emit(((kCtxIaMultiVgtParam - kPm4ContextRegBase) >> 2) | (d->gen != GcnGen::kSi ? 1u << 28 : 0u));
    emit(0x7Fu);
    pm4_set_context_reg(emit, 0x28A6Cu, 0u);         // VGT_GS_OUT_PRIM_TYPE
    pm4_set_context_reg(emit, 0x28C40u, 0u);         // PA_SC_SHADER_CONTROL
    for (uint32_t i = 1u; i < 8u; ++i) {
        pm4_set_context_reg(emit, 0x28C70u + i * 0x3Cu, 0u); // CB_COLOR1..7_INFO = INVALID
    }
    pm4_set_context_reg(emit, 0x28AB4u, 0u);     // VGT_REUSE_OFF
    pm4_set_context_reg(emit, 0x28AB8u, 0u);     // VGT_VTX_CNT_EN
    pm4_set_context_reg(emit, 0x28B94u, 0u); // VGT_STRMOUT_CONFIG
    pm4_set_context_reg(emit, 0x28B98u, 0u); // VGT_STRMOUT_BUFFER_CONFIG
    pm4_set_context_reg(emit, 0x28BE8u, f2u(1.0f)); // PA_CL_GB_VERT_CLIP_ADJ
    pm4_set_context_reg(emit, 0x28BECu, f2u(1.0f)); // PA_CL_GB_VERT_DISC_ADJ
    pm4_set_context_reg(emit, 0x28BF0u, f2u(1.0f)); // PA_CL_GB_HORZ_CLIP_ADJ
    pm4_set_context_reg(emit, 0x28BF4u, f2u(1.0f)); // PA_CL_GB_HORZ_DISC_ADJ
    pm4_set_context_reg(emit, 0x286D4u, 0u); // SPI_INTERP_CONTROL_0
    pm4_set_context_reg(emit, 0x286E8u, 0u); // SPI_TMPRING_SIZE
    uint32_t raster_cfg0 = 0u, raster_cfg1 = 0u;
    gcn_raster_config(d, &raster_cfg0, &raster_cfg1);
    pm4_set_context_reg(emit, 0x28350u, raster_cfg0); // PA_SC_RASTER_CONFIG
    pm4_set_context_reg(emit, 0x28354u, raster_cfg1); // PA_SC_RASTER_CONFIG_1
    pm4_set_context_reg(emit, kCtxVgtVertexReuseBlockCntl, 14u);
    pm4_set_context_reg(emit, kCtxVgtOutDeallocCntl, 16u);
    pm4_set_context_reg(emit, kCtxDbRenderControl, 0u);
    pm4_set_context_reg(emit, kCtxDbCountControl, d->gen == GcnGen::kSi ? 1u : 0u); // no sample counting
    pm4_set_context_reg(emit, kCtxDbRenderOverride, (2u << 0) | (2u << 2) | (2u << 4)); // FORCE_HIZ/HIS_DISABLE
    pm4_set_context_reg(emit, 0x28010u, 0u); // DB_RENDER_OVERRIDE2
    pm4_set_context_reg(emit, 0x28020u, f2u(0.0f)); // DB_DEPTH_BOUNDS_MIN
    pm4_set_context_reg(emit, 0x28024u, f2u(1.0f)); // DB_DEPTH_BOUNDS_MAX
    pm4_set_context_reg(emit, 0x28ABCu, 0u); // DB_HTILE_SURFACE
    pm4_set_context_reg(emit, 0x28AC0u, 0u); // DB_PRELOAD_CONTROL
    pm4_set_context_reg(emit, 0x28AC8u, 0u); // DB_SRESULTS_COMPARE_STATE0
    pm4_set_context_reg(emit, 0x28ACCu, 0u); // DB_SRESULTS_COMPARE_STATE1
    pm4_set_context_reg(emit, kCtxDbEqaa, kGcnDbEqaa);
    pm4_set_context_reg(emit, kCtxDbShaderControl, (1u << 4) | (1u << 12)); // EARLY_Z_THEN_LATE_Z | DEPTH_BEFORE_SHADER
    pm4_set_context_reg(emit, kCtxPaClVsOutCntl, 0u);
    pm4_set_context_reg(emit, 0x28820u, 0u); // PA_CL_NANINF_CNTL
    pm4_set_context_reg(emit, 0x28A00u, 0x04000400u); // PA_SU_POINT_SIZE (128x128 px)
    pm4_set_context_reg(emit, 0x28A04u, 0xFFFF0000u); // PA_SU_POINT_MINMAX
    pm4_set_context_reg(emit, kCtxPaSuLineCntl, 0x00000008u);    // 1 pixel wide lines
    pm4_set_context_reg(emit, kCtxPaScLineStipple, 0u);
    pm4_set_context_reg(emit, 0x28B78u, 0u); // PA_SU_POLY_OFFSET_DB_FMT_CNTL
    pm4_set_context_reg(emit, 0x28BD4u, 0u); // PA_SC_CENTROID_PRIORITY_0
    pm4_set_context_reg(emit, 0x28BD8u, 0u); // PA_SC_CENTROID_PRIORITY_1
    pm4_set_context_reg(emit, 0x28BDCu, 0u); // PA_SC_LINE_CNTL
    for (uint32_t i = 0; i < 16u; ++i) {
        pm4_set_context_reg(emit, 0x28BF8u + i * 4u, 0u); // PA_SC_AA_SAMPLE_LOCS_PIXEL_*
    }
    for (uint32_t i = 0; i < 4u; ++i) {
        pm4_set_context_reg(emit, 0x28210u + i * 8u, 0u);          // PA_SC_CLIPRECT_i_TL
        pm4_set_context_reg(emit, 0x28214u + i * 8u, 0x3FFF3FFFu); // PA_SC_CLIPRECT_i_BR
    }
    pm4_set_context_reg(emit, 0x28C7Cu, 0u); // CB_COLOR0_CMASK
    pm4_set_context_reg(emit, 0x28C80u, 0u); // CB_COLOR0_CMASK_SLICE
    pm4_set_context_reg(emit, 0x28C84u, 0u); // CB_COLOR0_FMASK
    pm4_set_context_reg(emit, 0x28C88u, 0u); // CB_COLOR0_FMASK_SLICE
    pm4_set_context_reg(emit, kCtxPaSuHwScreenOffset, 0u);
    pm4_set_context_reg(emit, kCtxPaScCliprectRule, 0xFFFFu);
    pm4_set_context_reg(emit, kCtxPaScEdgerule, 0xAAAAAAAAu);
    pm4_set_context_reg(emit, kCtxPaScModeCntl0, 0u);
    const uint32_t mode1 = gcn_sc_mode_cntl1(gcn_tile_pipes(d), true, false);
    pm4_set_context_reg(emit, kCtxPaScModeCntl1, mode1);
    pm4_set_context_reg(emit, kCtxPaScAaConfig, 0u);
    pm4_set_context_reg(emit, kCtxPaScAaMaskX0Y0X1Y0, 0xFFFFFFFFu);
    pm4_set_context_reg(emit, kCtxPaScAaMaskX0Y1X1Y1, 0xFFFFFFFFu);
    pm4_set_context_reg(emit, 0x28B70u, 0u); // DB_ALPHA_TO_MASK
    d->msaa = GcnMsaaRegs{};
    d->msaa.mode1 = mode1;

    // SPI VS -> PS wiring (4 params: COLOR=0, SPEC=1, UV0=2, UV1=3)
    pm4_set_context_reg(emit, kCtxSpiVsOutConfig, (3u << 1)); // VS_EXPORT_COUNT = 3 (4 params)
    for (uint32_t i = 0; i < 4u; ++i) {
        pm4_set_context_reg(emit, kCtxSpiPsInputCntl0 + i * 4u, i & 0xFFu);
    }
    pm4_set_context_reg(emit, kCtxSpiPsInputEna, (1u << 1));   // PERSP_CENTER_ENA
    pm4_set_context_reg(emit, kCtxSpiPsInputAddr, (1u << 1));  // PERSP_CENTER_ENA
    pm4_set_context_reg(emit, kCtxSpiPsInControl, 4u);         // NUM_INTERP = 4
    pm4_set_context_reg(emit, kCtxSpiBarycCntl, 0u);
    pm4_set_context_reg(emit, kCtxSpiShaderPosFormat, 4u);     // POS0 = SPI_SHADER_4COMP (4)
    pm4_set_context_reg(emit, kCtxSpiShaderZFormat, 0u);
    pm4_set_context_reg(emit, kCtxSpiShaderColFormat, 4u);     // COL0 = SPI_SHADER_FP16_ABGR (4)

    d->pipeline_inited = true;
}

// --- Hardware 2D Acceleration (CP_DMA / DMA_DATA when CP is live) ---
bool gcn_emit_dma_copy(GcnDev* d, uint64_t dst_mc, uint64_t src_mc, uint32_t bytes) {
    if (!d->ring_ready || bytes == 0u) return false;
    if (!gcn_sys_read_sync(d, src_mc - d->vram_mc_base, bytes)) return false;
    constexpr uint32_t kMaxDmaChunk = 0x1FFFFCu; // 4-byte aligned max <= 21-bit byte count (0x1FFFFF)
    auto emit = [d](uint32_t dw) { gcn_ring_emit(d, dw); };
    uint32_t off = 0u;
    while (off < bytes) {
        const uint32_t chunk = (bytes - off > kMaxDmaChunk) ? kMaxDmaChunk : (bytes - off);
        const uint64_t s = src_mc + off;
        const uint64_t t = dst_mc + off;
        if (!gcn_ring_wait_space(d, 12u)) return false;
        if (d->gen == GcnGen::kSi) {
            // SI PACKET3_CP_DMA (5 payload dwords)
            emit(pm4_type3(kPm4CpDma, 5u));
            emit(static_cast<uint32_t>(s & 0xFFFFFFFFu));
            emit(static_cast<uint32_t>((s >> 32) & 0xFFu) | (1u << 31)); // CP_SYNC
            emit(static_cast<uint32_t>(t & 0xFFFFFFFFu));
            emit(static_cast<uint32_t>((t >> 32) & 0xFFu));
            emit(chunk);
        } else {
            // CIK / VI PACKET3_DMA_DATA (6 payload dwords)
            emit(pm4_type3(kPm4DmaData, 6u));
            emit((0u << 29) | (0u << 20) | (1u << 31)); // SRC=ADDR, DST=ADDR, CP_SYNC
            emit(static_cast<uint32_t>(s & 0xFFFFFFFFu));
            emit(static_cast<uint32_t>(s >> 32));
            emit(static_cast<uint32_t>(t & 0xFFFFFFFFu));
            emit(static_cast<uint32_t>(t >> 32));
            emit(chunk);
        }
        off += chunk;
        if (off < bytes) gcn_ring_commit(d);
    }
    return true;
}

const char* gcn_chip_name(uint16_t did, GcnGen* out_gen) {
    if (did >= 0x6780u && did <= 0x679Fu) { *out_gen = GcnGen::kSi;  return "amd-tahiti"; }
    if (did >= 0x6800u && did <= 0x681Fu) { *out_gen = GcnGen::kSi;  return "amd-pitcairn"; }
    if (did >= 0x6820u && did <= 0x683Fu) { *out_gen = GcnGen::kSi;  return "amd-verde"; }
    if (did >= 0x6600u && did <= 0x663Fu) { *out_gen = GcnGen::kSi;  return "amd-oland"; }
    if (did >= 0x6660u && did <= 0x666Fu) { *out_gen = GcnGen::kSi;  return "amd-hainan"; }
    if (did >= 0x6640u && did <= 0x665Fu) { *out_gen = GcnGen::kCik; return "amd-bonaire"; }
    if (did >= 0x67A0u && did <= 0x67BFu) { *out_gen = GcnGen::kCik; return "amd-hawaii"; }
    if (did >= 0x9830u && did <= 0x983Fu) { *out_gen = GcnGen::kCik; return "amd-kabini"; }
    if (did >= 0x1304u && did <= 0x131Du) { *out_gen = GcnGen::kCik; return "amd-kaveri"; }
    if (did >= 0x9850u && did <= 0x985Fu) { *out_gen = GcnGen::kCik; return "amd-mullins"; }
    if (did >= 0x6900u && did <= 0x691Fu) { *out_gen = GcnGen::kVi;  return "amd-topaz"; }
    if (did >= 0x6920u && did <= 0x693Fu) { *out_gen = GcnGen::kVi;  return "amd-tonga"; }
    if (did == 0x7300u)                   { *out_gen = GcnGen::kVi;  return "amd-fiji"; }
    if (did >= 0x67C0u && did <= 0x67DFu) { *out_gen = GcnGen::kVi;  return "amd-polaris10"; }
    if (did >= 0x67E0u && did <= 0x67FFu) { *out_gen = GcnGen::kVi;  return "amd-polaris11"; }
    if (did >= 0x6980u && did <= 0x699Fu) { *out_gen = GcnGen::kVi;  return "amd-polaris12"; }
    if (did >= 0x9870u && did <= 0x987Fu) { *out_gen = GcnGen::kVi;  return "amd-carrizo"; }
    if (did == 0x98E4u)                   { *out_gen = GcnGen::kVi;  return "amd-stoney"; }
    *out_gen = GcnGen::kCik;
    return "amd-gcn";
}

} // namespace fb::gcn
