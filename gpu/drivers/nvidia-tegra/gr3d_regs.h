// NVIDIA Tegra20/30 GR3D register offsets and fields (class 0x60)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

// Offsets and fields from grate tgr_3d.xml.h (file:line), the others from the grate RE docs and the Ouya handover
namespace fb::tegra::gr3d {

constexpr uint32_t kAttribPtr0 = 0x100, kAttribMode0 = 0x101;   // tgr_3d.xml.h:136,140
constexpr uint32_t attrib_ptr(uint32_t i) { return kAttribPtr0 + 2u * i; }
constexpr uint32_t attrib_mode(uint32_t i) { return kAttribMode0 + 2u * i; }
constexpr uint32_t kVpAttribInOutSelect = 0x120;                // tgr_3d.xml.h:150
constexpr uint32_t kIndexPtr = 0x121, kDrawParams = 0x122;      // tgr_3d.xml.h:184,186
constexpr uint32_t kDrawPrimitives = 0x123;                     // tgr_3d.xml.h:196
constexpr uint32_t kVpUploadInstId = 0x205, kVpUploadInst = 0x206; // tgr_3d.xml.h:202,204
constexpr uint32_t kVpUploadConstId = 0x207, kVpUploadConst = 0x208; // tgr_3d.xml.h:206,208
constexpr uint32_t kLinkerInst0 = 0x300;                        // tgr_3d.xml.h:210
constexpr uint32_t kCullFaceLinkerSetup = 0x343;                // tgr_3d.xml.h:214
constexpr uint32_t kPolygonOffsetUnits = 0x344, kPolygonOffsetFactor = 0x345; // tgr_3d.xml.h:223,225
constexpr uint32_t kPointParams = 0x346, kPointSize = 0x347;    // tgr_3d.xml.h:227,229
constexpr uint32_t kPointCoordRange = 0x348;                    // max s, max t, min s, min t; tgr_3d.xml.h:231-237
constexpr uint32_t kLineParams = 0x34c, kHalfLineWidth = 0x34d; // tgr_3d.xml.h:239,241
constexpr uint32_t kScissorHoriz = 0x350, kScissorVert = 0x351; // tgr_3d.xml.h:243,249
constexpr uint32_t kViewportXBias = 0x352, kViewportZBias = 0x354; // x, y, z bias, x, y, z scale; tgr_3d.xml.h:255-265
constexpr uint32_t kGuardbandWidth = 0x358;                     // width, height, depth; tgr_3d.xml.h:267-271
constexpr uint32_t kStencilFront1 = 0x400, kStencilBack1 = 0x401; // tgr_3d.xml.h:273,279
constexpr uint32_t kStencilParams = 0x402, kDepthTestParams = 0x403; // tgr_3d.xml.h:285,289
constexpr uint32_t kDepthRangeNear = 0x404, kDepthRangeFar = 0x405;  // tgr_3d.xml.h:295,297
constexpr uint32_t kZsUpdate = 0x40c;   // 6 after depth/stencil test changes (libardrv SetZOperation, handover)
constexpr uint32_t kLateTest = 0x40f;   // 0x48, 0x60 with a discarding program and stencil; 0x50/0x70/0x78 lock up
constexpr uint32_t kFpPseqUploadInstBufferFlush = 0x500;        // tgr_3d.xml.h:299
constexpr uint32_t kFpPseqCfg = 0x501, kFpPseqUnk503 = 0x503;
constexpr uint32_t kFpPseqEngineInst = 0x520;                   // tgr_3d.xml.h:301
constexpr uint32_t kFpPseqUploadInst = 0x541;                   // tgr_3d.xml.h:305
constexpr uint32_t kFpPseqQuadId = 0x545, kFpPseqDwCfg = 0x546; // tgr_3d.xml.h:307,309
constexpr uint32_t kFpUploadMfuSched = 0x601;                   // tgr_3d.xml.h:315
constexpr uint32_t kFpUploadMfuInstId = 0x603, kFpUploadMfuInst = 0x604; // tgr_3d.xml.h:321,323
constexpr uint32_t kFpUploadTexInst = 0x701;                    // tgr_3d.xml.h:327
constexpr uint32_t kTexturePointer0 = 0x710, kTextureDesc0 = 0x720; // tgr_3d.xml.h:329,333
constexpr uint32_t kTextureDesc3_0 = 0x750;                     // NPOT chains and cubes (grate_state.c, libGLESv2_tegra)
constexpr uint32_t texture_pointer(uint32_t u) { return kTexturePointer0 + u; }
constexpr uint32_t texture_desc1(uint32_t u) { return kTextureDesc0 + 2u * u; }
constexpr uint32_t texture_desc3(uint32_t u) { return kTextureDesc3_0 + u; }
constexpr uint32_t kFpUploadAluSched = 0x801;                   // tgr_3d.xml.h:365
constexpr uint32_t kFpUploadAluInstId = 0x803, kFpUploadAluInst = 0x804; // tgr_3d.xml.h:371,373
constexpr uint32_t kFpUploadAluInstComplement = 0x806;          // tgr_3d.xml.h:375
constexpr uint32_t kFpConst0 = 0x820;                           // tgr_3d.xml.h:377
constexpr uint32_t kFpUploadDwInst = 0x901;                     // tgr_3d.xml.h:383
constexpr uint32_t kRtEnable = 0x903;                           // tgr_3d.xml.h:385
constexpr uint32_t kFdcControl = 0xa00;                         // tgr_3d.xml.h:404
constexpr uint32_t kUnitMask = 0xb00;                           // write mask of the two units: 1, 2, 3 = both
constexpr uint32_t kRtPtr0 = 0xe00, kRtParams0 = 0xe10;         // tgr_3d.xml.h:407,411
constexpr uint32_t rt_ptr(uint32_t rt) { return kRtPtr0 + rt; }
constexpr uint32_t rt_params(uint32_t rt) { return kRtParams0 + rt; }
constexpr uint32_t kAluBufferSize = 0xe20, kTramSetup = 0xe21;  // tgr_3d.xml.h:421,427
constexpr uint32_t kFpUploadInstIdCommon = 0xe22;               // tgr_3d.xml.h:433
constexpr uint32_t kDither = 0xe26;                             // tgr_3d.xml.h:435
constexpr uint32_t kTexCacheCtl = 0xe27;                        // 2 after every draw (libardrv NvArdDrawArrays)
constexpr uint32_t kStencilFront2 = 0xe28, kStencilBack2 = 0xe29; // tgr_3d.xml.h:437
constexpr uint32_t kPixelSpill = 0xe2a;                         // per unit, split programs
constexpr uint32_t kUnitSetup = 0xe41;                          // per unit (NvArdi_InitSLI)

// DRAW_PARAMS (tgr_3d.xml.h:186-194)
constexpr uint32_t kIndexNone = 0, kIndexU8 = 1, kIndexU16 = 2, kIndexU32 = 3; // tgr_3d.xml.h:40-43; u32 verified on Tegra30
constexpr uint32_t kDrawFlush = 0xc0000000u;
constexpr uint32_t draw_params(uint32_t index_mode, bool provoking_last, uint32_t prim) {
    return (index_mode & 3u) << 28 | (provoking_last ? 1u : 0u) << 27 | (prim & 7u) << 24 | kDrawFlush;
}
constexpr uint32_t kMaxDrawCount = (1u << 11) - 1u; // conservative: count - 1 in 12 bits (handover)
constexpr uint32_t draw_primitives(uint32_t count) { return (count - 1u) << 20; }
enum Prim : uint32_t { kPrimPoints, kPrimLines, kPrimLineLoop, kPrimLineStrip, kPrimTriangles, kPrimTriangleStrip,
                       kPrimTriangleFan }; // tgr_3d.xml.h:44-50

// CULL_FACE_LINKER_SETUP (tgr_3d.xml.h:214-221)
constexpr uint32_t kCullNone = 0, kCullCcw = 1, kCullCw = 2, kCullBoth = 3; // tgr_3d.xml.h:53-56
constexpr uint32_t kFrontCw = 0x8000u;
constexpr uint32_t kLinkerUnk = 0x2e38u << 18;
constexpr uint32_t kMaxLinks = 32;

// ATTRIB_MODE (tgr_3d.xml.h:140-148), types tgr_3d.xml.h:57-71
enum AttribType : uint32_t { kAttribUbyte = 0, kAttribUshort = 4, kAttribUint = 8, kAttribFixed16 = 0xc,
                             kAttribFloat32 = 0xd, kAttribFloat16 = 0xe };
constexpr uint32_t kAttribSigned = 2, kAttribNorm = 1;
constexpr uint32_t attrib_mode_val(uint32_t type, uint32_t size, uint32_t stride) { return type | size << 4 | stride << 8; }
constexpr uint32_t kMaxAttribStride = (1u << 24) - 1u;

// Pixel formats (tgr_3d.xml.h:72-87)
enum PixelFormat : uint32_t {
    kFmtA8 = 1, kFmtL8 = 2, kFmtS8 = 3, kFmtLA88 = 4, kFmtRGB565 = 6, kFmtRGBA5551 = 9, kFmtRGBA4444 = 0xa,
    kFmtD16Linear = 0xb, kFmtD16Nonlinear = 0xc, kFmtRGBA8888 = 0xd, kFmtBGRA8888 = 0xe, kFmtRGBAFp32 = 0x12,
    kFmtDXT1 = 0x16, kFmtDXT3 = 0x18, kFmtDXT5 = 0x19, kFmtETC1 = 0x1a,
};

// RT_PARAMS (tgr_3d.xml.h:411-419); bit 1: the sampler's blocked layout (libardrv SetFrameBuffer)
constexpr uint32_t kRtDither = 1u, kRtBlocked = 2u, kRtTiled = 0x04000000u;
constexpr uint32_t rt_params_val(uint32_t fmt, uint32_t pitch) { return (fmt & 0x1fu) << 2 | (pitch & 0x1ffffu) << 8; }
constexpr uint32_t kRtEnableDepth = 0x10000u;                   // tgr_3d.xml.h:402
// Render targets: depth, colour buffer 0, stencil, register spill; colour buffers 1.. from 5 (fp::color_rt)
constexpr uint32_t kRtDepth = 0, kRtStencil = 2, kRtSpill = 4;

// Depth and stencil (tgr_3d.xml.h:273-297, 437-445; stencil ops 100-107, compare functions 88-95 in GL order)
constexpr uint32_t kDepthTest = 0x8u, kDepthWrite = 0x100u, kDepthUnk = 0x200u;
constexpr uint32_t kStencilTest = 0x20u, kStencilWriteEarly = 0x40u, kStencilUnk = 0x8u;
enum StencilOp : uint32_t { kOpZero, kOpKeep, kOpReplace, kOpIncr, kOpDecr, kOpInvert, kOpIncrWrap, kOpDecrWrap };

// TEXTURE_DESC1/2 (tgr_3d.xml.h:333-361)
constexpr uint32_t kDesc1MagLinear = 0x20000000u, kDesc1MinLinearWithin = 0x10000000u,
                   kDesc1MinLinearBetween = 0x08000000u, kDesc1Compressed = 0x10u, kDesc1MirrorS = 0x8u,
                   kDesc1MirrorT = 0x4u, kDesc1ClampS = 0x2u, kDesc1ClampT = 0x1u;
constexpr uint32_t kDesc1Blocked = 0x50u, kDesc1Cube = 0x80u; // grate_state.c (libGLESv2_tegra)
constexpr uint32_t desc1_format(uint32_t fmt) { return (fmt & 0x1fu) << 8; }
constexpr uint32_t kDesc2MipmapDisable = 0x80u, kDesc2Npot = 0x40u;

// Units: the pixel pipelines of Tegra30 (two, broadcast), Tegra20 has one
constexpr uint32_t kUnitBoth = 3u;

// FP program sequencer slots: 356 on Tegra30 (libardrv context), 300 on Tegra20 (libgrate)
constexpr uint32_t pseq_slots(bool t30) { return t30 ? 356u : 300u; }

// Register spill render target (libardrv NvArdGetRegSpillBufferStride)
constexpr uint32_t kSpillFormat = 0x14u, kSpillPitch = 356u * 16u, kSpillRows = 64u;
constexpr uint32_t kPixelSpillBytes = 65536u;

} // namespace fb::tegra::gr3d
