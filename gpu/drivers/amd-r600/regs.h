// Registers of AMD R600/R700 (TeraScale 1) graphics: addresses and fields
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

// Fields after AMD R6xx_3D_Registers (rev 1.0, Jan 2009) and the R6xx/R7xx 3D programming guide; registers that
// document lacks after Linux drivers/gpu/drm/radeon r600d.h and rv770d.h.
namespace fb::r600::reg {

// Memory controller, host data path
constexpr uint32_t kR600McVmFbLocation = 0x2180, kR700McVmFbLocation = 0x2024;
constexpr uint32_t kRamcfg = 0x2408, kR700McArbRamcfg = 0x2760; // r600d.h:128, rv770d.h:212
constexpr uint32_t kConfigMemsize = 0x5428;                     // r600d.h:95, bytes of VRAM
constexpr uint32_t kHdpHostPathCntl = 0x2c00, kHdpTilingConfig = 0x2f3c, kHdpDebug1 = 0x2f34;
constexpr uint32_t kHdpMemCoherencyFlushCntl = 0x5480;
constexpr uint32_t kHdpRegs = 0x2c14, kHdpRegsStride = 0x18, kHdpRegsCount = 32; // r600.c:2090 HDP init
constexpr uint32_t kDcpTilingConfig = 0x6ca0, kDmaTilingConfig = 0x3ec4, kDmaTilingConfig2 = 0xd0b8;
constexpr uint32_t kR700DmaTilingConfig = 0x3ec8; // rv770d.h:383
constexpr uint32_t kArbPop = 0x2418, kArbGdecRdCntl = 0x246c;
constexpr uint32_t kEnableTc128 = 1u << 30;

// Graphics block management
constexpr uint32_t kGrbmCntl = 0x8000, kGrbmStatus = 0x8010, kGrbmSoftReset = 0x8020;
constexpr uint32_t kGrbmGuiActive = 1u << 31;
constexpr uint32_t kSoftResetCp = 1u << 0;
constexpr uint32_t kWaitUntil = 0x8040;
constexpr uint32_t kWait3dIdle = 1u << 15, kWait3dIdleClean = 1u << 17;

// Command processor
constexpr uint32_t kCpMeCntl = 0x86d8, kCpMeHalt = 1u << 28, kCpPfpHalt = 1u << 26;
constexpr uint32_t kCpRbBase = 0xc100, kCpRbCntl = 0xc104, kCpRbRptrWr = 0xc108, kCpRbRptrAddr = 0xc10c,
                   kCpRbRptrAddrHi = 0xc110, kCpRbWptr = 0xc114, kCpRbRptr = 0x8700, kCpRbWptrDelay = 0x8704;
constexpr uint32_t kRbNoUpdate = 1u << 27, kRbRptrWrEna = 1u << 31, kBufSwap32 = 2u << 16;
constexpr uint32_t kCpIntCntl = 0xc124, kCpSemWaitTimer = 0x85bc, kCpDebug = 0xc1fc;
constexpr uint32_t kCpQueueThresholds = 0x8760, kCpMeqThresholds = 0x8764, kCpPerfmonCntl = 0x87fc;
constexpr uint32_t kCpMeRamRaddr = 0xc158, kCpMeRamWaddr = 0xc15c, kCpMeRamData = 0xc160;
constexpr uint32_t kCpPfpUcodeAddr = 0xc150, kCpPfpUcodeData = 0xc154;
constexpr uint32_t kScratchReg0 = 0x8500, kScratchUmsk = 0x8540, kScratchAddr = 0x8544;

// Tiling and pipe configuration
constexpr uint32_t kGbTilingConfig = 0x98f0, kCcRbBackendDisable = 0x98f4, kCcGcShaderPipeConfig = 0x8950;
constexpr uint32_t kGbPipeTilingShift = 1, kGbBankTilingShift = 4, kGbGroupSizeShift = 6, kGbRowTilingShift = 8,
                   kGbBankSwapsShift = 11, kGbSampleSplitShift = 14, kGbBackendMapShift = 16;

// Fixed configuration registers (SET_CONFIG_REG)
constexpr uint32_t kVgtVtxVectEjectReg = 0x88b0, kVgtCacheInvalidation = 0x88c4, kVgtGsPerEs = 0x88c8,
                   kVgtEsPerGs = 0x88cc, kVgtGsVertexReuse = 0x88d4, kVgtGsPerVs = 0x88e8,
                   kVgtPrimitiveType = 0x8958, kVgtIndexType = 0x895c, kVgtNumInstances = 0x8974;
constexpr uint32_t kPaClEnhance = 0x8a14, kPaScLineStippleState = 0x8b10, kPaScMultiChipCntl = 0x8b20,
                   kPaScForceEovMaxCnts = 0x8b24, kPaScAaSampleLocs2s = 0x8b40, kPaScAaSampleLocs4s = 0x8b44,
                   kPaScAaSampleLocs8sWd0 = 0x8b48, kPaScAaSampleLocs8sWd1 = 0x8b4c, kPaScFifoSize = 0x8bcc,
                   kPaScEnhance = 0x8bf0;
constexpr uint32_t kSqConfig = 0x8c00, kSqGprResourceMgmt1 = 0x8c04, kSqGprResourceMgmt2 = 0x8c08,
                   kSqThreadResourceMgmt = 0x8c0c, kSqStackResourceMgmt1 = 0x8c10, kSqStackResourceMgmt2 = 0x8c14,
                   kSqMsFifoSizes = 0x8cf0, kSqDynGprSizeSimdAb0 = 0x8db0;
// Geometry shader rings: base [39:8], size in 256 bytes (0 disables); item sizes in dwords
constexpr uint32_t kSqEsgsRingBase = 0x8c40, kSqEsgsRingSize = 0x8c44, kSqGsvsRingBase = 0x8c48, kSqGsvsRingSize = 0x8c4c;
constexpr uint32_t kSqEsgsRingItemsize = 0x288a8, kSqGsvsRingItemsize = 0x288ac, kSqGsVertItemsize = 0x288c8,
                   kSqPgmCfOffsetGs = 0x288d4, kSqPgmCfOffsetEs = 0x288d8;
constexpr uint32_t kVgtGsOutPrimType = 0x28a6c;
constexpr uint32_t kVgtGsMaxVertOut = 0x28b38; // R700, UNVERIFIED: no R700 register document; Mesa r600d.h:3389
constexpr uint32_t kSxExportBufferSizes = 0x900c, kSxDebug1 = 0x9054;
constexpr uint32_t kSpiConfigCntl = 0x9100, kSpiConfigCntl1 = 0x913c;
// TA_CNTL_AUX DISABLE_CUBE_WRAP: cube maps take the sampler's clamp per face; clear the TA forces wrap, which
// filters across faces (UNVERIFIED beyond "CubeMap Clamp Policy Override"; Mesa r600_state.c:1865, 1937)
constexpr uint32_t kTaDisableCubeWrap = 1u << 0;
constexpr uint32_t kTaCntlAux = 0x9508, kTcCntl = 0x9608, kTcpCntl = 0x9610, kVcEnhance = 0x9714;
constexpr uint32_t kDbDebug = 0x9830, kDbWatermarks = 0x9838, kDbDebug3 = 0x98b0, kDbDebug4 = 0x9b8c;
constexpr uint32_t kSmxSarCtl0 = 0xa008, kSmxDcCtl0 = 0xa020, kSmxEventCtl = 0xa02c;
constexpr uint32_t kCgtsSysTccDisable = 0x3f90, kCgtsUserSysTccDisable = 0x3f94, kCgtsTccDisable = 0x9148,
                   kCgtsUserTccDisable = 0x914c;

// Context registers (SET_CONTEXT_REG)
constexpr uint32_t kDbDepthSize = 0x28000, kDbDepthView = 0x28004, kDbDepthBase = 0x2800c, kDbDepthInfo = 0x28010,
                   kDbHtileDataBase = 0x28014, kDbStencilClear = 0x28028, kDbDepthClear = 0x2802c;
constexpr uint32_t kPaScScreenScissorTl = 0x28030, kPaScScreenScissorBr = 0x28034;
constexpr uint32_t kCbColor0Base = 0x28040, kCbColor0Size = 0x28060, kCbColor0View = 0x28080, kCbColor0Info = 0x280a0,
                   kCbColor0Tile = 0x280c0, kCbColor0Frag = 0x280e0, kCbColor0Mask = 0x28100;
constexpr uint32_t kCbClearRed = 0x28120;
constexpr uint32_t kPaScWindowOffset = 0x28200, kPaScWindowScissorTl = 0x28204, kPaScWindowScissorBr = 0x28208,
                   kPaScClipRectRule = 0x2820c, kPaScEdgeRule = 0x28230;
constexpr uint32_t kCbTargetMask = 0x28238, kCbShaderMask = 0x2823c;
constexpr uint32_t kPaScGenericScissorTl = 0x28240, kPaScGenericScissorBr = 0x28244,
                   kPaScVportScissor0Tl = 0x28250, kPaScVportScissor0Br = 0x28254,
                   kPaScVportZmin0 = 0x282d0, kPaScVportZmax0 = 0x282d4;
constexpr uint32_t kSxMisc = 0x28350;
constexpr uint32_t kVgtMaxVtxIndx = 0x28400, kVgtMinVtxIndx = 0x28404, kVgtIndxOffset = 0x28408,
                   kVgtMultiPrimIbResetIndx = 0x2840c;
constexpr uint32_t kSxAlphaTestControl = 0x28410, kCbBlendRed = 0x28414, kCbFogRed = 0x28424,
                   kDbStencilRefMask = 0x28430, kDbStencilRefMaskBf = 0x28434, kSxAlphaRef = 0x28438;
constexpr uint32_t kPaClVportXscale0 = 0x2843c;
constexpr uint32_t kSpiVsOutId0 = 0x28614, kSpiPsInputCntl0 = 0x28644, kSpiVsOutConfig = 0x286c4,
                   kSpiPsInControl0 = 0x286cc, kSpiPsInControl1 = 0x286d0, kSpiInterpControl0 = 0x286d4,
                   kSpiInputZ = 0x286d8, kSpiFogCntl = 0x286dc;
constexpr uint32_t kCbBlend0Control = 0x28780;
constexpr uint32_t kDbDepthControl = 0x28800, kCbBlendControl = 0x28804, kCbColorControl = 0x28808,
                   kDbShaderControl = 0x2880c, kPaClClipCntl = 0x28810, kPaSuScModeCntl = 0x28814,
                   kPaClVteCntl = 0x28818, kPaClVsOutCntl = 0x2881c, kPaClNaninfCntl = 0x28820;
constexpr uint32_t kSqPgmStartPs = 0x28840, kSqPgmResourcesPs = 0x28850, kSqPgmExportsPs = 0x28854,
                   kSqPgmStartVs = 0x28858, kSqPgmResourcesVs = 0x28868, kSqPgmStartGs = 0x2886c,
                   kSqPgmResourcesGs = 0x2887c, kSqPgmStartEs = 0x28880, kSqPgmResourcesEs = 0x28890,
                   kSqPgmStartFs = 0x28894, kSqPgmResourcesFs = 0x288a4, kSqPgmCfOffsetPs = 0x288cc;
// Constant buffers of the kcache, 16 per stage: base [39:8] and size in lines of 16 constants (R6xx registers)
constexpr uint32_t kSqAluConstBufferSizePs = 0x28140, kSqAluConstBufferSizeVs = 0x28180,
                   kSqAluConstCachePs = 0x28940, kSqAluConstCacheVs = 0x28980, kSqAluConstBufferSizeGs = 0x281c0,
                   kSqAluConstCacheGs = 0x289c0;
constexpr uint32_t kPaSuPointSize = 0x28a00, kPaSuPointMinmax = 0x28a04, kPaSuLineCntl = 0x28a08,
                   kPaScLineStipple = 0x28a0c, kVgtOutputPathCntl = 0x28a10, kVgtGsMode = 0x28a40,
                   kPaScModeCntl = 0x28a4c, kVgtPrimitiveIdEn = 0x28a84, kVgtMultiPrimIbResetEn = 0x28a94,
                   kVgtStrmoutEn = 0x28ab0, kVgtReuseOff = 0x28ab4, kVgtVtxCntEn = 0x28ab8,
                   kVgtStrmoutBufferEn = 0x28b20;
constexpr uint32_t kPaScLineCntl = 0x28c00, kPaScAaConfig = 0x28c04, kPaSuVtxCntl = 0x28c08,
                   kPaClGbVertClipAdj = 0x28c0c, kPaScAaSampleLocsMctx = 0x28c1c, kCbClrcmpControl = 0x28c30,
                   kPaScAaMask = 0x28c48, kVgtVertexReuseBlockCntl = 0x28c58, kVgtOutDeallocCntl = 0x28c5c;
constexpr uint32_t kDbAlphaToMask = 0x28d44; // UNVERIFIED: no R6xx document; Mesa r600d.h S_028D44_*, r600_state.c:368
constexpr uint32_t kCbShaderControl = 0x287a0;
constexpr uint32_t kDbRenderControl = 0x28d0c, kDbRenderOverride = 0x28d10, kDbHtileSurface = 0x28d24,
                   kDbSresultsCompareState1 = 0x28d2c, kDbPreloadControl = 0x28d30, kDbPrefetchLimit = 0x28d34;
// DB_RENDER_CONTROL: Z and stencil expansion to colour target 0, the first lit sample of each pixel
constexpr uint32_t kDbDepthCopy = 1u << 2, kDbStencilCopy = 1u << 3, kDbCopyCentroid = 1u << 7,
                   kDbZpassIncrementDisable = 1u << 11;
constexpr uint32_t kDbR700PerfectZpassCounts = 1u << 15; // UNVERIFIED: Mesa r600d.h:778, set at r600_state.c:1614
constexpr uint32_t kDbNoopCullDisable = 1u << 9;          // DB_RENDER_OVERRIDE
constexpr uint32_t kPaSuPolyOffsetDbFmtCntl = 0x28df8, kPaSuPolyOffsetClamp = 0x28dfc;

// Constant files
constexpr uint32_t kSqAluConstant0 = 0x30000; // PS c0..c255, VS c256..c511
constexpr uint32_t kSqVtxBaseVtxLoc = 0x3cff0, kSqVtxStartInstLoc = 0x3cff4;
constexpr uint32_t kTdPsSamplerBorderRed = 0xa400, kTdGsSamplerBorderRed = 0xa800; // 16 bytes per sampler

// Resource and sampler slots of the stages (Mesa r600d.h:3823; UNVERIFIED in AMD documents)
constexpr uint32_t kResPs = 0, kResVs = 160, kResFs = 320, kResGs = 336;
constexpr uint32_t kSampPs = 0, kSampVs = 18, kSampGs = 36;

// CB_COLOR*_INFO
constexpr uint32_t cb_format(uint32_t f) { return f << 2; }
constexpr uint32_t cb_array_mode(uint32_t m) { return m << 8; }
constexpr uint32_t cb_number_type(uint32_t t) { return t << 12; }
constexpr uint32_t cb_comp_swap(uint32_t s) { return s << 16; }
constexpr uint32_t kCbBlendClamp = 1u << 20, kCbBlendBypass = 1u << 22, kCbSourceFormat = 1u << 27;
constexpr uint32_t kCbTileFragEnable = 2u << 18; // TILE_MODE: CMASK and FMASK
// DB_DEPTH_INFO
constexpr uint32_t db_format(uint32_t f) { return f; }
constexpr uint32_t db_array_mode(uint32_t m) { return m << 15; }

// Array modes (CB_COLOR*_INFO, DB_DEPTH_INFO, SQ_TEX_RESOURCE_WORD0 TILE_MODE)
enum ArrayMode : uint32_t { kLinearGeneral = 0, kLinearAligned = 1, k1dTiledThin1 = 2, k2dTiledThin1 = 4 };
// NUMBER_TYPE / NUM_FORMAT
enum NumberType : uint32_t { kNumUnorm = 0, kNumSnorm = 1, kNumUint = 4, kNumSint = 5, kNumSrgb = 6, kNumFloat = 7 };
// DB formats
enum DepthFormat : uint32_t { kDepthInvalid = 0, kDepth16 = 1, kDepthX8_24 = 2, kDepth8_24 = 3, kDepth32Float = 6,
                              kDepthX24_8_32Float = 7 };

// Colour and texture data formats (CB FORMAT; SQ_TEX_RESOURCE_WORD1 and VTX DATA_FORMAT: R700 ISA VTX_WORD1)
enum DataFormat : uint32_t {
    kFmtInvalid = 0, kFmt8 = 1, kFmt4_4 = 2, kFmt3_3_2 = 3, kFmt16 = 5, kFmt16Float = 6, kFmt8_8 = 7,
    kFmt5_6_5 = 8, kFmt6_5_5 = 9, kFmt1_5_5_5 = 10, kFmt4_4_4_4 = 11, kFmt5_5_5_1 = 12, kFmt32 = 13,
    kFmt32Float = 14, kFmt16_16 = 15, kFmt16_16Float = 16, kFmt8_24 = 17, kFmtX24_8_32Float = 28, kFmt24_8 = 19, kFmt10_11_11 = 21,
    kFmt11_11_10 = 23, kFmt2_10_10_10 = 25, kFmt8_8_8_8 = 26, kFmt10_10_10_2 = 27, kFmt32_32 = 29,
    kFmt32_32Float = 30, kFmt16_16_16_16 = 31, kFmt16_16_16_16Float = 32, kFmt32_32_32_32 = 34,
    kFmt32_32_32_32Float = 35, kFmt32_32_32Float = 48, kFmtBc1 = 49, kFmtBc2 = 50, kFmtBc3 = 51,
    // texture codes of the R700 ISA FMT list (R6xx documents list none of these; UNVERIFIED there)
    kFmt10_11_11Float = 22, kFmt5_9_9_9SharedExp = 43, kFmtBc4 = 52, kFmtBc5 = 53,
};

// SQ_TEX_RESOURCE_WORD4 / VTX DST_SEL values
enum Sel : uint32_t { kSelX = 0, kSelY = 1, kSelZ = 2, kSelW = 3, kSel0 = 4, kSel1 = 5, kSelMask = 7 };

// SURFACE_SYNC coherency flags (PACKET3 CP_COHER_CNTL)
constexpr uint32_t kCoherCb0DestBase = 1u << 6, kCoherDbDestBase = 1u << 14, kCoherFullCache = 1u << 20,
                   kCoherTcAction = 1u << 23, kCoherVcAction = 1u << 24, kCoherCbAction = 1u << 25,
                   kCoherDbAction = 1u << 26, kCoherShAction = 1u << 27, kCoherSmxAction = 1u << 28;
constexpr uint32_t kCoherSo0DestBase = 1u << 2; // SO0-3_DEST_BASE_ENA 2-5, UNVERIFIED: linux r600d.h

// VGT events (VGT_EVENT_INITIATOR, r600d.h:569)
constexpr uint32_t kEventCacheFlushAndInvTs = 0x14, kEventZpassDone = 0x15, kEventCacheFlushAndInv = 0x16,
                   kEventSoVgtStreamoutFlush = 0x1f, kEventSampleStreamoutStats = 0x20,
                   kEventVgtFlush = 0x24; // "Used when GS ring buffer sizes are changed"

// Type-3 packets of the R6xx/R7xx 3D programming guide 5.3 not in common/pm4.h
constexpr uint32_t kPm4ContextControl = 0x28, kPm4MeInitialize = 0x44, kPm4SurfaceBaseUpdate = 0x73,
                   kPm4StartCmdbuf = 0x24, kPm4WaitRegMem = 0x3c;
// Stream out, UNVERIFIED: no R6xx document; linux r600d.h:545-566 and 1607-1710, Mesa r600_streamout.c
constexpr uint32_t kPm4StrmoutBufferUpdate = 0x34, kPm4StrmoutBaseUpdate = 0x72;
constexpr uint32_t kVgtStrmoutBufferSize0 = 0x28ad0; // SIZE, VTX_STRIDE, BASE, OFFSET; 16 bytes per buffer
constexpr uint32_t kCpStrmoutCntl = 0x8490; // OFFSET_UPDATE_DONE 0

// Primitive types (VGT_PRIMITIVE_TYPE)
constexpr uint32_t kPrimTriList = 4, kPrimRectList = 17;

} // namespace fb::r600::reg
