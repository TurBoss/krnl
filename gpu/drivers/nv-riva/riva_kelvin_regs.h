// NVIDIA GeForce3 and GeForce4 Ti (NV20, NV25, NV28): PGRAPH context of the channel and kelvin 3D methods
// (rnndb nv20_3d.xml, nouveau gr nv20.c/nv25.c, nouveau_vieux nv20_*)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::riva::kv {

// PGRAPH of NV2x
constexpr uint32_t kGrDebug4 = 0x400090, kGrCtxControl = 0x400144, kGrSurface = 0x400710, kGrState = 0x400714;
constexpr uint32_t kGrRdiIndex = 0x400750, kGrRdiData = 0x400754, kGrCtxTable = 0x400780;
constexpr uint32_t kGrTile = 0x400900;
constexpr uint32_t kPfbUnk324 = 0x100324;
constexpr uint32_t kDebug3AutoCtx = 0xf3ce0475; // 0x4: the context switches without interrupts

// Instance memory: the table of channel contexts and the context of channel 0
constexpr uint32_t kCtxTable = 0x13000, kCtxTableBytes = 32 * 4, kGrCtx = 0x14000;
constexpr uint32_t kGrCtxBytes20 = 0x37f0, kGrCtxBytes25 = 0x3724;

// Classes
constexpr uint32_t kClsKelvin20 = 0x0097, kClsKelvin25 = 0x0597;

// Methods
constexpr uint32_t kNotify = 0x104, kFlipSetRead = 0x120;
constexpr uint32_t kDmaTex0 = 0x184, kDmaTex1 = 0x188, kDmaColor = 0x194, kDmaZeta = 0x198, kDmaHierz = 0x1b0, kUnk1ac = 0x1ac;
constexpr uint32_t kRtHoriz = 0x200, kRtVert = 0x204, kRtFormat = 0x208, kRtPitch = 0x20c, kColorOffset = 0x210, kZetaOffset = 0x214;
constexpr uint32_t kHierzPitch = 0x22c, kHierzOffset = 0x230;
constexpr uint32_t kRcInAlpha = 0x260, kRcFinal0 = 0x288, kRcFinal1 = 0x28c, kUnk290 = 0x290, kLightModel = 0x294;
constexpr uint32_t kFogMode = 0x29c, kFogCoord = 0x2a0, kFogEnable = 0x2a4, kFogColor = 0x2a8;
constexpr uint32_t kClipMode = 0x2b4, kClipHoriz = 0x2c0, kClipVert = 0x2e0, kClipWindows = 8;
constexpr uint32_t kAlphaFuncEnable = 0x300, kBlendEnable = 0x304, kCullEnable = 0x308, kDepthTestEnable = 0x30c, kDitherEnable = 0x310;
constexpr uint32_t kLightingEnable = 0x314, kPointParamsEnable = 0x318, kLineSmoothEnable = 0x320, kPolySmoothEnable = 0x324;
constexpr uint32_t kStencilEnable = 0x32c, kPolyOffsetPointEnable = 0x330;
constexpr uint32_t kAlphaFunc = 0x33c, kAlphaRef = 0x340, kBlendSrc = 0x344, kBlendDst = 0x348, kBlendColor = 0x34c, kBlendEquation = 0x350;
constexpr uint32_t kDepthFunc = 0x354, kColorMask = 0x358, kDepthWrite = 0x35c, kStencilMask = 0x360, kStencilFunc = 0x364;
constexpr uint32_t kStencilRef = 0x368, kStencilFuncMask = 0x36c, kStencilOpFail = 0x370, kStencilOpZfail = 0x374, kStencilOpZpass = 0x378;
constexpr uint32_t kShadeModel = 0x37c, kLineWidth = 0x380, kPolyOffsetFactor = 0x384, kPolyModeFront = 0x38c;
constexpr uint32_t kDepthRangeNear = 0x394, kCullFace = 0x39c, kNormalizeEnable = 0x3a4, kSeparateSpecular = 0x3b8, kEnabledLights = 0x3bc;
constexpr uint32_t kTexGenMode = 0x3c0, kTexMatrixEnable = 0x420, kPointSize = 0x43c, kProjection = 0x680;
constexpr uint32_t kFogCoeff = 0x9c0, kUnk9f8 = 0x9f8, kUnk9fc = 0x9fc, kUnka1c = 0xa1c;
constexpr uint32_t kViewportTranslate = 0xa20, kRcConstColor0 = 0xa60, kRcConstColor1 = 0xa80, kRcOutAlpha = 0xaa0, kRcInRgb = 0xac0;
constexpr uint32_t kViewportScale = 0xaf0;
constexpr uint32_t kPolyStippleEnable = 0x147c, kPolyStipple = 0x1480;
constexpr uint32_t kVtxPos4f = 0x1518, kVtxCol4i = 0x156c, kVtxCol23i = 0x158c, kVtxFog1f = 0x1698, kEdgeflagEnable = 0x16bc;
constexpr uint32_t kLightTwoSide = 0x17c4, kLogicOpEnable = 0x17bc, kLogicOp = 0x17c0, kUnk17cc = 0x17cc;
constexpr uint32_t kUnk17e0 = 0x17e0, kUnk17ec = 0x17ec, kTexShaderCull = 0x17f8, kBeginEnd = 0x17fc;
constexpr uint32_t kVtxAttr4f = 0x1a00;
constexpr uint32_t kDepthClamp = 0x1d78, kMultisample = 0x1d7c, kUnk1d80 = 0x1d80, kUnk1d84 = 0x1d84, kUnk1d88 = 0x1d88;
constexpr uint32_t kClearDepthValue = 0x1d8c, kClearValue = 0x1d90, kClearBuffers = 0x1d94, kUnk1da4 = 0x1da4;
constexpr uint32_t kRcColor0 = 0x1e20, kRcOutRgb = 0x1e40, kRcEnable = 0x1e60, kUnk1e68 = 0x1e68, kTexRcomp = 0x1e6c, kTexShaderOp = 0x1e70;
constexpr uint32_t kEngine = 0x1e94, kUnk1e98 = 0x1e98;

constexpr uint32_t vtx_tex4f(uint32_t u) { return u < 3 ? 0x15a0 + 0x28 * u : 0x1620; }
constexpr uint32_t tex_offset(uint32_t u) { return 0x1b00 + 0x40 * u; }
constexpr uint32_t tex_format(uint32_t u) { return 0x1b04 + 0x40 * u; }
constexpr uint32_t tex_wrap(uint32_t u) { return 0x1b08 + 0x40 * u; }
constexpr uint32_t tex_enable(uint32_t u) { return 0x1b0c + 0x40 * u; }
constexpr uint32_t tex_filter(uint32_t u) { return 0x1b14 + 0x40 * u; }
constexpr uint32_t tex_border(uint32_t u) { return 0x1b24 + 0x40 * u; }

// Method values
constexpr uint32_t kGlNever = 0x200;                                 // + PipeCompare
constexpr uint32_t kBeginTriangles = 5, kBeginStop = 0;
constexpr uint32_t kRtLinear = 0x100, kRtSwizzled = 0x200, kRtZ16 = 0x10, kRtZ24S8 = 0x20;
constexpr uint32_t kRtR5G6B5 = 3, kRtX8R8G8B8 = 5, kRtA8R8G8B8 = 8;
constexpr uint32_t kRtLog2WShift = 16, kRtLog2HShift = 24;          // swizzled targets, as NV2A and NV30 have them
constexpr uint32_t kClearZ = 0x1, kClearStencil = 0x2, kClearR = 0x10, kClearG = 0x20, kClearB = 0x40, kClearA = 0x80;
constexpr uint32_t kFogLinearSigned = 0x2601, kFogCoordFog = 6;
constexpr uint32_t kEngineFixed = 4, kLightViewerNonlocal = 0x20000, kShadeSmooth = 0x1d01, kPolyFill = 0x1b02;
constexpr uint32_t kCullBack = 0x405, kFrontCcw = 0x901, kLogicCopy = 0x1503, kLogicClear = 0x1500;
constexpr uint32_t kStencilKeep = 0x1e00, kBlendAdd = 0x8006, kRcompLequal = 6, kFogExpSigned = 0x800;

// TEX_FORMAT: levels at 16 (as NV2A has them; rnndb and nouveau_vieux name bit 19 MIPMAP and set bit 16)
constexpr uint32_t kTfDma0 = 0x1, kTfBorderColor = 0x8, kTf2d = 0x20, kTfFmtShift = 8, kTfLevelsShift = 16;
constexpr uint32_t kTfLog2UShift = 20, kTfLog2VShift = 24, kTfLog2PShift = 28;
constexpr uint32_t kTfA1R5G5B5 = 0x02, kTfA4R4G4B4 = 0x04, kTfR5G6B5 = 0x05, kTfA8R8G8B8 = 0x06, kTfX8R8G8B8 = 0x07;
constexpr uint32_t kWrapRepeat = 1, kWrapMirror = 2, kWrapEdge = 3, kWrapBorder = 4, kWrapClampGl = 5;
// TEX_ENABLE: level of detail clamps in 4.8 fixed point; TEX_FILTER: bias in signed 5.8 fixed point
constexpr uint32_t kTeEnable = 0x40000000, kTeMaxLodShift = 6, kTeMinLodShift = 18, kTeLodMask = 0xfff;
constexpr uint32_t kTfiKernel = 0x2000, kTfiBiasMask = 0x1fff, kTfiMinShift = 16, kTfiMagShift = 24;
constexpr uint32_t kFilterNearest = 1, kFilterLinear = 2; // + 2 nearest level, + 4 between levels (minification)
constexpr uint32_t kShaderTexture2d = 1;

// Register combiners: one input byte is source | usage | mapping
constexpr uint32_t kRcZero = 0x0, kRcConst0 = 0x1, kRcFog = 0x3, kRcPrimary = 0x4, kRcSecondary = 0x5, kRcTexture0 = 0x8;
constexpr uint32_t kRcSpare0 = 0xc, kRcSpare0PlusSecondary = 0xe;
constexpr uint32_t kRcAlpha = 0x10; // RGB portion: alpha replicated; alpha portion: alpha, else blue
constexpr uint32_t kRcIdentity = 0x00, kRcInvert = 0x20, kRcExpand = 0x40, kRcExpandNegate = 0x60;
constexpr uint32_t kRcShiftA = 24, kRcShiftB = 16, kRcShiftC = 8, kRcShiftD = 0;
constexpr uint32_t kRcOutCdShift = 0, kRcOutAbShift = 4, kRcOutSumShift = 8;
constexpr uint32_t kRcCdDot = 0x1000, kRcAbDot = 0x2000, kRcMux = 0x4000, kRcBias = 0x8000, kRcScale2 = 0x10000, kRcScale4 = 0x20000;
constexpr uint32_t kRcAbBlueToAlpha = 0x80000; // RGB portion: the dot product of A and B to alpha as well (NV2A)
constexpr uint32_t kRcUniqueC0 = 0x1000, kRcUniqueC1 = 0x10000, kRcMuxMsb = 0x100; // RC_ENABLE beside the count
constexpr uint32_t kRcFinalClampSum = 0x80;   // spare0 + secondary clamped to [0, 1]
constexpr uint32_t kMaxCombiners = 8;

constexpr uint32_t kUnits = 4;
constexpr uint32_t kHierzMaxW = 2048, kHierzMaxH = 2048; // NV25: the hierarchical depth buffer of the driver covers this

} // namespace fb::riva::kv
