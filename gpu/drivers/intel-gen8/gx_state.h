// Intel Gen8 to Gen11 packers of the indirect state structures and the media / GPGPU commands
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Written from the PRMs: BDW vol 2b/2d, SKL/KBL vol 2a/2d, ICL vol 2a/2d.

#pragma once

#include "gx.h"

namespace fb::gen8::gx {

// SKL vol 2d, BDW vol 2d, ICL vol 2d; 16 dwords on all three (BDW: DW12-15 reserved)
template <uint32_t G> struct RENDER_SURFACE_STATE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 16;
    static constexpr uint32_t SURFTYPE_1D = 0, SURFTYPE_2D = 1, SURFTYPE_3D = 2, SURFTYPE_CUBE = 3, SURFTYPE_BUFFER = 4,
                              SURFTYPE_STRBUF = 5, SURFTYPE_NULL = 7;
    static constexpr uint32_t VALIGN_4 = 1, VALIGN_8 = 2, VALIGN_16 = 3;
    static constexpr uint32_t HALIGN_4 = 1, HALIGN_8 = 2, HALIGN_16 = 3;
    static constexpr uint32_t LINEAR = 0, WMAJOR = 1, XMAJOR = 2, YMAJOR = 3;
    static constexpr uint32_t NORMAL_MODE = 0, PROGRESSIVE_FRAME = 2, INTERLACED_FRAME = 3;
    static constexpr uint32_t RTROTATE_0DEG = 0, RTROTATE_90DEG = 1, RTROTATE_180DEG = 2, RTROTATE_270DEG = 3;
    static constexpr uint32_t MSFMT_MSS = 0, MSFMT_DEPTH_STENCIL = 1;
    static constexpr uint32_t MULTISAMPLECOUNT_1 = 0, MULTISAMPLECOUNT_2 = 1, MULTISAMPLECOUNT_4 = 2, MULTISAMPLECOUNT_8 = 3,
                              MULTISAMPLECOUNT_16 = 4; // 16: SKL+
    static constexpr uint32_t TRMODE_NONE = 0, TRMODE_TILEYF = 1, TRMODE_TILEYS = 2;
    static constexpr uint32_t GPU_COHERENT = 0, IA_COHERENT = 1;
    // AUX_MCS on BDW, AUX_CCS_D and AUX_CCS_E since SKL
    static constexpr uint32_t AUX_NONE = 0, AUX_MCS = 1, AUX_CCS_D = 1, AUX_APPEND = 2, AUX_HIZ = 3, AUX_CCS_E = 5;
    static constexpr uint32_t SCS_ZERO = 0, SCS_ONE = 1, SCS_RED = 4, SCS_GREEN = 5, SCS_BLUE = 6, SCS_ALPHA = 7;
    static constexpr uint32_t CC_ZERO = 0, CC_ONE = 1; // BDW clear colour bits
    uint32_t SurfaceType = SURFTYPE_1D;
    bool SurfaceArray = false;
    bool ASTCEnable = false; // SKL+
    uint32_t SurfaceFormat = 0;
    uint32_t SurfaceVerticalAlignment = 0, SurfaceHorizontalAlignment = 0;
    uint32_t TileMode = LINEAR;
    bool VerticalLineStride = false, VerticalLineStrideOffset = false;
    bool SamplerL2BypassModeDisable = false;     // BDW
    bool SamplerL2OutofOrderModeDisable = false; // SKL+, the same bit
    bool RenderCacheReadWriteMode = false;
    uint32_t MediaBoundaryPixelMode = NORMAL_MODE;
    bool CubeFaceEnableNegativeX = false, CubeFaceEnablePositiveX = false, CubeFaceEnableNegativeY = false;
    bool CubeFaceEnablePositiveY = false, CubeFaceEnableNegativeZ = false, CubeFaceEnablePositiveZ = false;
    bool EnableUnormPathInColorPipe = false; // ICL
    uint32_t MOCS = 0;
    float BaseMipLevel = 0.0f; // U4.1
    bool CornerTexelMode = false, SampleTapDiscardDisable = false; // ICL
    uint32_t SurfaceQPitch = 0; // rows / 4
    uint32_t Height = 0, Width = 0, Depth = 0;
    bool TileAddressMappingMode = false, StandardTilingModeExtensions = false; // ICL
    uint32_t SurfacePitch = 0;
    uint32_t RenderTargetAndSampleUnormRotation = RTROTATE_0DEG;
    uint32_t MinimumArrayElement = 0, RenderTargetViewExtent = 0;
    uint32_t MultisampledSurfaceStorageFormat = MSFMT_MSS, NumberofMultisamples = MULTISAMPLECOUNT_1;
    uint32_t MultisamplePositionPaletteIndex = 0;
    uint32_t XOffset = 0, YOffset = 0; // pixels / 4, rows / 4
    bool EWADisableForCube = false;
    uint32_t TiledResourceMode = TRMODE_NONE; // SKL+
    uint32_t CoherencyType = GPU_COHERENT;
    uint32_t MipTailStartLOD = 0; // SKL+
    uint32_t SurfaceMinLOD = 0, MIPCountLOD = 0;
    bool SeparateUVPlaneEnable = false;
    bool HalfPitchforChroma = false, YUVInterpolationEnable = false; // ICL
    uint32_t AuxiliarySurfaceQPitch = 0; // rows / 4
    uint32_t XOffsetforUorUVPlane = 0, YOffsetforUorUVPlane = 0;
    uint32_t AuxiliarySurfacePitch = 0, AuxiliarySurfaceMode = AUX_NONE;
    bool MemoryCompressionMode = false, MemoryCompressionEnable = false; // SKL+
    // BDW: one CC_ZERO / CC_ONE bit each; SKL+: 32 bits in DW12-15
    uint32_t RedClearColor = 0, GreenClearColor = 0, BlueClearColor = 0, AlphaClearColor = 0;
    uint32_t ShaderChannelSelectRed = SCS_ZERO, ShaderChannelSelectGreen = SCS_ZERO;
    uint32_t ShaderChannelSelectBlue = SCS_ZERO, ShaderChannelSelectAlpha = SCS_ZERO;
    float ResourceMinLOD = 0.0f; // U4.8
    uint64_t SurfaceBaseAddress = 0;
    uint64_t AuxiliarySurfaceBaseAddress = 0;
    uint32_t XOffsetforVPlane = 0, YOffsetforVPlane = 0;
    uint32_t AuxiliaryTableIndexforMediaCompressedSurface = 0; // SKL+
    bool ClearValueAddressEnable = false;                      // ICL
    uint32_t QuiltHeight = 0, QuiltWidth = 0;                  // SKL+
    float HierarchicalDepthClearValue = 0.0f;                  // SKL+, with AUX_HIZ
    uint64_t ClearColorAddress = 0;                            // ICL, also of the depth clear value
    bool ClearColorConversionEnable = false;                   // ICL

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = static_cast<uint32_t>(u(SurfaceType, 29, 31) | u(SurfaceArray, 28, 28) | u(SurfaceFormat, 18, 26) |
                                      u(SurfaceVerticalAlignment, 16, 17) | u(SurfaceHorizontalAlignment, 14, 15) |
                                      u(TileMode, 12, 13) | u(VerticalLineStride, 11, 11) | u(VerticalLineStrideOffset, 10, 10) |
                                      u(G == 80 ? SamplerL2BypassModeDisable : SamplerL2OutofOrderModeDisable, 9, 9) |
                                      u(RenderCacheReadWriteMode, 8, 8) | u(MediaBoundaryPixelMode, 6, 7) |
                                      u(CubeFaceEnableNegativeX, 5, 5) | u(CubeFaceEnablePositiveX, 4, 4) |
                                      u(CubeFaceEnableNegativeY, 3, 3) | u(CubeFaceEnablePositiveY, 2, 2) |
                                      u(CubeFaceEnableNegativeZ, 1, 1) | u(CubeFaceEnablePositiveZ, 0, 0));
        dw[1] = static_cast<uint32_t>(u(MOCS, 24, 30) | uf(BaseMipLevel, 19, 23, 1) | u(SurfaceQPitch, 0, 14));
        dw[2] = static_cast<uint32_t>(u(Height, 16, 29) | u(Width, 0, 13));
        dw[3] = static_cast<uint32_t>(u(Depth, 21, 31) | u(SurfacePitch, 0, 17));
        dw[4] = static_cast<uint32_t>(u(RenderTargetAndSampleUnormRotation, 29, 30) | u(MinimumArrayElement, 18, 28) |
                                      u(RenderTargetViewExtent, 7, 17) | u(MultisampledSurfaceStorageFormat, 6, 6) |
                                      u(NumberofMultisamples, 3, 5) | u(MultisamplePositionPaletteIndex, 0, 2));
        dw[5] = static_cast<uint32_t>(u(XOffset, 25, 31) | u(YOffset, 21, 23) | u(EWADisableForCube, 20, 20) |
                                      u(CoherencyType, 14, 14) | u(SurfaceMinLOD, 4, 7) | u(MIPCountLOD, 0, 3));
        // planar and auxiliary fields share bits, only those of the surface kind are set
        dw[6] = static_cast<uint32_t>(u(SeparateUVPlaneEnable, 31, 31) | u(AuxiliarySurfaceQPitch, 16, 30) |
                                      u(XOffsetforUorUVPlane, 16, 29) | u(YOffsetforUorUVPlane, 0, 13) |
                                      u(AuxiliarySurfacePitch, 3, 11) | u(AuxiliarySurfaceMode, 0, 2));
        dw[7] = static_cast<uint32_t>(u(ShaderChannelSelectRed, 25, 27) | u(ShaderChannelSelectGreen, 22, 24) |
                                      u(ShaderChannelSelectBlue, 19, 21) | u(ShaderChannelSelectAlpha, 16, 18) |
                                      uf(ResourceMinLOD, 0, 11, 8));
        put64(dw + 8, a(SurfaceBaseAddress, 0, 63));
        uint64_t aux = a(AuxiliarySurfaceBaseAddress, 12, 63) | u(XOffsetforVPlane, 48, 61) | u(YOffsetforVPlane, 32, 45);
        for (uint32_t i = 12; i < kLength; ++i) dw[i] = 0;
        if constexpr (G == 80) {
            dw[7] |= static_cast<uint32_t>(u(RedClearColor, 31, 31) | u(GreenClearColor, 30, 30) | u(BlueClearColor, 29, 29) |
                                           u(AlphaClearColor, 28, 28));
        } else {
            dw[0] |= static_cast<uint32_t>(u(ASTCEnable, 27, 27));
            dw[5] |= static_cast<uint32_t>(u(TiledResourceMode, 18, 19) | u(MipTailStartLOD, 8, 11));
            dw[7] |= static_cast<uint32_t>(u(MemoryCompressionMode, 31, 31) | u(MemoryCompressionEnable, 30, 30));
            aux |= u(AuxiliaryTableIndexforMediaCompressedSurface, 21, 31) | u(QuiltHeight, 5, 9) | u(QuiltWidth, 0, 4);
            dw[12] = RedClearColor | static_cast<uint32_t>(f(HierarchicalDepthClearValue, 0));
            dw[13] = GreenClearColor, dw[14] = BlueClearColor, dw[15] = AlphaClearColor;
        }
        if constexpr (G >= 110) {
            dw[1] |= static_cast<uint32_t>(u(EnableUnormPathInColorPipe, 31, 31) | u(CornerTexelMode, 18, 18) |
                                           u(SampleTapDiscardDisable, 15, 15));
            dw[3] |= static_cast<uint32_t>(u(TileAddressMappingMode, 20, 20) | u(StandardTilingModeExtensions, 19, 19));
            dw[6] |= static_cast<uint32_t>(u(HalfPitchforChroma, 30, 30) | u(YUVInterpolationEnable, 15, 15));
            aux |= u(ClearValueAddressEnable, 10, 10);
            if (ClearValueAddressEnable) { // the clear value lies in memory instead
                dw[12] = static_cast<uint32_t>(a(ClearColorAddress, 6, 31) | u(ClearColorConversionEnable, 5, 5));
                dw[13] = static_cast<uint32_t>(u(ClearColorAddress >> 32, 0, 15));
                dw[14] = dw[15] = 0;
            }
        }
        put64(dw + 10, aux);
    }
};

// SKL vol 2d, BDW vol 2d, ICL vol 2d
template <uint32_t G> struct SAMPLER_STATE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t DX10OGL = 0, DX9 = 1; // ICL: OGL and 8BIT
    static constexpr uint32_t CLAMP_MODE_NONE = 0, CLAMP_MODE_OGL = 2;
    static constexpr uint32_t MIPFILTER_NONE = 0, MIPFILTER_NEAREST = 1, MIPFILTER_LINEAR = 3;
    static constexpr uint32_t MAPFILTER_NEAREST = 0, MAPFILTER_LINEAR = 1, MAPFILTER_ANISOTROPIC = 2;
    static constexpr uint32_t LEGACY = 0, EWA_APPROXIMATION = 1;
    static constexpr uint32_t KEYFILTER_KILL_ON_ANY_MATCH = 0, KEYFILTER_REPLACE_BLACK = 1;
    static constexpr uint32_t PREFILTEROP_ALWAYS = 0, PREFILTEROP_NEVER = 1, PREFILTEROP_LESS = 2, PREFILTEROP_EQUAL = 3,
                              PREFILTEROP_LEQUAL = 4, PREFILTEROP_GREATER = 5, PREFILTEROP_NOTEQUAL = 6, PREFILTEROP_GEQUAL = 7;
    static constexpr uint32_t CUBECTRLMODE_PROGRAMMED = 0, CUBECTRLMODE_OVERRIDE = 1;
    static constexpr uint32_t MIPNONE = 0, MIPFILTER = 1;
    static constexpr uint32_t STD_FILTER = 0, COMPARISON = 1, MINIMUM = 2, MAXIMUM = 3;
    static constexpr uint32_t RATIO21 = 0, RATIO41 = 1, RATIO61 = 2, RATIO81 = 3, RATIO101 = 4, RATIO121 = 5, RATIO141 = 6,
                              RATIO161 = 7;
    static constexpr uint32_t FULL = 0, HIGH = 1, MED = 2, LOW = 3;
    // Texture Coordinate Mode (BDW vol 2a)
    static constexpr uint32_t TCM_WRAP = 0, TCM_MIRROR = 1, TCM_CLAMP = 2, TCM_CUBE = 3, TCM_CLAMP_BORDER = 4,
                              TCM_MIRROR_ONCE = 5, TCM_HALF_BORDER = 6;
    bool SamplerDisable = false;
    bool CPSLODCompensationEnable = false; // ICL
    uint32_t TextureBorderColorMode = DX10OGL;
    uint32_t LODPreClampMode = CLAMP_MODE_NONE;
    float BaseMipLevel = 0.0f;         // BDW, U4.1
    uint32_t CoarseLODQualityMode = 0; // SKL+, the same bits
    uint32_t MipModeFilter = MIPFILTER_NONE, MagModeFilter = MAPFILTER_NEAREST, MinModeFilter = MAPFILTER_NEAREST;
    float TextureLODBias = 0.0f; // S4.8
    uint32_t AnisotropicAlgorithm = LEGACY; // "LOD algorithm" on KBL and ICL
    float MinLOD = 0.0f, MaxLOD = 0.0f;     // U4.8
    bool ChromaKeyEnable = false;
    uint32_t ChromaKeyIndex = 0, ChromaKeyMode = KEYFILTER_KILL_ON_ANY_MATCH;
    uint32_t ShadowFunction = PREFILTEROP_ALWAYS;
    uint32_t CubeSurfaceControlMode = CUBECTRLMODE_PROGRAMMED;
    uint64_t BorderColorPointer = 0; // Indirect State Pointer, dynamic state offset
    bool ReturnFilterWeightforBorderTexels = false, ReturnFilterWeightforNullTexels = false; // ICL
    bool SRGBDECODE = false;                                                                // ICL
    uint32_t LODClampMagnificationMode = MIPNONE;
    bool AllowlowqualityLODcalculation = false; // ICL
    uint32_t ReductionType = STD_FILTER;        // SKL+
    uint32_t MaximumAnisotropy = RATIO21;
    bool UAddressMagFilterRoundingEnable = false, UAddressMinFilterRoundingEnable = false;
    bool VAddressMagFilterRoundingEnable = false, VAddressMinFilterRoundingEnable = false;
    bool RAddressMagFilterRoundingEnable = false, RAddressMinFilterRoundingEnable = false;
    uint32_t TrilinearFilterQuality = FULL;
    bool NonnormalizedCoordinateEnable = false;
    bool ReductionTypeEnable = false; // SKL+
    uint32_t TCXAddressControlMode = TCM_WRAP, TCYAddressControlMode = TCM_WRAP, TCZAddressControlMode = TCM_WRAP;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = static_cast<uint32_t>(u(SamplerDisable, 31, 31) | u(TextureBorderColorMode, 29, 29) | u(LODPreClampMode, 27, 28) |
                                      (G == 80 ? uf(BaseMipLevel, 22, 26, 1) : u(CoarseLODQualityMode, 22, 26)) |
                                      u(MipModeFilter, 20, 21) | u(MagModeFilter, 17, 19) | u(MinModeFilter, 14, 16) |
                                      sf(TextureLODBias, 1, 13, 8) | u(AnisotropicAlgorithm, 0, 0));
        dw[1] = static_cast<uint32_t>(uf(MinLOD, 20, 31, 8) | uf(MaxLOD, 8, 19, 8) | u(ChromaKeyEnable, 7, 7) |
                                      u(ChromaKeyIndex, 5, 6) | u(ChromaKeyMode, 4, 4) | u(ShadowFunction, 1, 3) |
                                      u(CubeSurfaceControlMode, 0, 0));
        dw[2] = static_cast<uint32_t>(a(BorderColorPointer, 6, 23) | u(LODClampMagnificationMode, 0, 0));
        dw[3] = static_cast<uint32_t>(u(MaximumAnisotropy, 19, 21) | u(UAddressMagFilterRoundingEnable, 18, 18) |
                                      u(UAddressMinFilterRoundingEnable, 17, 17) | u(VAddressMagFilterRoundingEnable, 16, 16) |
                                      u(VAddressMinFilterRoundingEnable, 15, 15) | u(RAddressMagFilterRoundingEnable, 14, 14) |
                                      u(RAddressMinFilterRoundingEnable, 13, 13) | u(TrilinearFilterQuality, 11, 12) |
                                      u(NonnormalizedCoordinateEnable, 10, 10) | u(TCXAddressControlMode, 6, 8) |
                                      u(TCYAddressControlMode, 3, 5) | u(TCZAddressControlMode, 0, 2));
        if constexpr (G >= 90) dw[3] |= static_cast<uint32_t>(u(ReductionType, 22, 23) | u(ReductionTypeEnable, 9, 9));
        if constexpr (G >= 110) {
            dw[0] |= static_cast<uint32_t>(u(CPSLODCompensationEnable, 30, 30));
            dw[2] |= static_cast<uint32_t>(u(ReturnFilterWeightforBorderTexels, 3, 3) | u(ReturnFilterWeightforNullTexels, 2, 2) |
                                           u(SRGBDECODE, 1, 1));
            dw[3] |= static_cast<uint32_t>(u(AllowlowqualityLODcalculation, 24, 24));
        }
    }
};

// SKL vol 2d, BDW vol 2d, ICL vol 2d; float or integer border colour per surface format, DX9 mode packs UNORM8 in DW0
template <uint32_t G> struct SAMPLER_BORDER_COLOR_STATE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 4;
    float BorderColorFloatRed = 0.0f, BorderColorFloatGreen = 0.0f, BorderColorFloatBlue = 0.0f, BorderColorFloatAlpha = 0.0f;
    uint32_t BorderColor32bitRed = 0, BorderColor32bitGreen = 0, BorderColor32bitBlue = 0, BorderColor32bitAlpha = 0; // U32 / S31
    uint32_t BorderColor8bitRed = 0, BorderColor8bitGreen = 0, BorderColor8bitBlue = 0, BorderColor8bitAlpha = 0;     // DX9

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = static_cast<uint32_t>(f(BorderColorFloatRed, 0) | BorderColor32bitRed | u(BorderColor8bitAlpha, 24, 31) |
                                      u(BorderColor8bitBlue, 16, 23) | u(BorderColor8bitGreen, 8, 15) | u(BorderColor8bitRed, 0, 7));
        dw[1] = static_cast<uint32_t>(f(BorderColorFloatGreen, 0)) | BorderColor32bitGreen;
        dw[2] = static_cast<uint32_t>(f(BorderColorFloatBlue, 0)) | BorderColor32bitBlue;
        dw[3] = static_cast<uint32_t>(f(BorderColorFloatAlpha, 0)) | BorderColor32bitAlpha;
    }
};

// SKL vol 2d, BDW vol 2d, ICL vol 2d: the common dword; up to 8 BLEND_STATE_ENTRY follow it (544 bits in all)
template <uint32_t G> struct BLEND_STATE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 1;
    bool AlphaToCoverageEnable = false, IndependentAlphaBlendEnable = false, AlphaToOneEnable = false;
    bool AlphaToCoverageDitherEnable = false, AlphaTestEnable = false;
    uint32_t AlphaTestFunction = 0; // 3D_Compare_Function
    bool ColorDitherEnable = false;
    uint32_t XDitherOffset = 0, YDitherOffset = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = static_cast<uint32_t>(u(AlphaToCoverageEnable, 31, 31) | u(IndependentAlphaBlendEnable, 30, 30) |
                                      u(AlphaToOneEnable, 29, 29) | u(AlphaToCoverageDitherEnable, 28, 28) |
                                      u(AlphaTestEnable, 27, 27) | u(AlphaTestFunction, 24, 26) | u(ColorDitherEnable, 23, 23) |
                                      u(XDitherOffset, 21, 22) | u(YDitherOffset, 19, 20));
    }
};

// SKL vol 2d, BDW vol 2d, ICL vol 2d
template <uint32_t G> struct BLEND_STATE_ENTRY {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t COLORCLAMP_UNORM = 0, COLORCLAMP_SNORM = 1, COLORCLAMP_RTFORMAT = 2;
    static constexpr uint32_t BLENDFUNCTION_ADD = 0, BLENDFUNCTION_SUBTRACT = 1, BLENDFUNCTION_REVERSE_SUBTRACT = 2,
                              BLENDFUNCTION_MIN = 3, BLENDFUNCTION_MAX = 4;
    bool LogicOpEnable = false;
    uint32_t LogicOpFunction = 0; // 3D_Logic_Op_Function
    bool PreBlendSourceOnlyClampEnable = false;
    uint32_t ColorClampRange = COLORCLAMP_UNORM;
    bool PreBlendColorClampEnable = false, PostBlendColorClampEnable = false;
    bool ColorBufferBlendEnable = false;
    uint32_t SourceBlendFactor = 0, DestinationBlendFactor = 0, ColorBlendFunction = BLENDFUNCTION_ADD; // 3D_Color_Buffer_Blend_*
    uint32_t SourceAlphaBlendFactor = 0, DestinationAlphaBlendFactor = 0, AlphaBlendFunction = BLENDFUNCTION_ADD;
    bool WriteDisableAlpha = false, WriteDisableRed = false, WriteDisableGreen = false, WriteDisableBlue = false;

    void pack(uint32_t* dw) const {
        using namespace pk;
        put64(dw, u(LogicOpEnable, 63, 63) | u(LogicOpFunction, 59, 62) | u(PreBlendSourceOnlyClampEnable, 36, 36) |
                      u(ColorClampRange, 34, 35) | u(PreBlendColorClampEnable, 33, 33) | u(PostBlendColorClampEnable, 32, 32) |
                      u(ColorBufferBlendEnable, 31, 31) | u(SourceBlendFactor, 26, 30) | u(DestinationBlendFactor, 21, 25) |
                      u(ColorBlendFunction, 18, 20) | u(SourceAlphaBlendFactor, 13, 17) | u(DestinationAlphaBlendFactor, 8, 12) |
                      u(AlphaBlendFunction, 5, 7) | u(WriteDisableAlpha, 3, 3) | u(WriteDisableRed, 2, 2) |
                      u(WriteDisableGreen, 1, 1) | u(WriteDisableBlue, 0, 0));
    }
};

// SKL vol 2d, BDW vol 2d, ICL vol 2d; the stencil reference values are here on BDW only
template <uint32_t G> struct COLOR_CALC_STATE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 6;
    static constexpr uint32_t ALPHATEST_UNORM8 = 0, ALPHATEST_FLOAT32 = 1;
    uint32_t StencilReferenceValue = 0, BackfaceStencilReferenceValue = 0; // BDW
    bool RoundDisableFunctionDisable = false;
    uint32_t AlphaTestFormat = ALPHATEST_UNORM8;
    uint32_t AlphaReferenceValueAsUNORM8 = 0;
    float AlphaReferenceValueAsFLOAT32 = 0.0f;
    float BlendConstantColorRed = 0.0f, BlendConstantColorGreen = 0.0f, BlendConstantColorBlue = 0.0f;
    float BlendConstantColorAlpha = 0.0f;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = static_cast<uint32_t>(u(RoundDisableFunctionDisable, 15, 15) | u(AlphaTestFormat, 0, 0));
        if constexpr (G == 80)
            dw[0] |= static_cast<uint32_t>(u(StencilReferenceValue, 24, 31) | u(BackfaceStencilReferenceValue, 16, 23));
        dw[1] = static_cast<uint32_t>(u(AlphaReferenceValueAsUNORM8, 0, 7) | f(AlphaReferenceValueAsFLOAT32, 0));
        dw[2] = static_cast<uint32_t>(f(BlendConstantColorRed, 0)), dw[3] = static_cast<uint32_t>(f(BlendConstantColorGreen, 0));
        dw[4] = static_cast<uint32_t>(f(BlendConstantColorBlue, 0)), dw[5] = static_cast<uint32_t>(f(BlendConstantColorAlpha, 0));
    }
};

// SKL vol 2d, BDW vol 2d, ICL vol 2d
template <uint32_t G> struct CC_VIEWPORT {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2;
    float MinimumDepth = 0.0f, MaximumDepth = 0.0f;

    void pack(uint32_t* dw) const {
        dw[0] = static_cast<uint32_t>(pk::f(MinimumDepth, 0)), dw[1] = static_cast<uint32_t>(pk::f(MaximumDepth, 0));
    }
};

// SKL vol 2d, BDW vol 2d, ICL vol 2d
template <uint32_t G> struct SF_CLIP_VIEWPORT {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 16;
    float ViewportMatrixElementm00 = 0.0f, ViewportMatrixElementm11 = 0.0f, ViewportMatrixElementm22 = 0.0f;
    float ViewportMatrixElementm30 = 0.0f, ViewportMatrixElementm31 = 0.0f, ViewportMatrixElementm32 = 0.0f;
    float XMinClipGuardband = 0.0f, XMaxClipGuardband = 0.0f, YMinClipGuardband = 0.0f, YMaxClipGuardband = 0.0f;
    float XMinViewPort = 0.0f, XMaxViewPort = 0.0f, YMinViewPort = 0.0f, YMaxViewPort = 0.0f;

    void pack(uint32_t* dw) const {
        const float v[kLength] = {ViewportMatrixElementm00, ViewportMatrixElementm11, ViewportMatrixElementm22,
                                  ViewportMatrixElementm30, ViewportMatrixElementm31, ViewportMatrixElementm32,
                                  0.0f, 0.0f,
                                  XMinClipGuardband, XMaxClipGuardband, YMinClipGuardband, YMaxClipGuardband,
                                  XMinViewPort, XMaxViewPort, YMinViewPort, YMaxViewPort};
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = static_cast<uint32_t>(pk::f(v[i], 0));
    }
};

// SKL vol 2d, BDW vol 2d, ICL vol 2d
template <uint32_t G> struct SCISSOR_RECT {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2;
    uint32_t ScissorRectangleYMin = 0, ScissorRectangleXMin = 0, ScissorRectangleYMax = 0, ScissorRectangleXMax = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = static_cast<uint32_t>(u(ScissorRectangleYMin, 16, 31) | u(ScissorRectangleXMin, 0, 15));
        dw[1] = static_cast<uint32_t>(u(ScissorRectangleYMax, 16, 31) | u(ScissorRectangleXMax, 0, 15));
    }
};

// SKL vol 2d, BDW vol 2d (SW generated on ICL); the table is 32-byte aligned on BDW, 64-byte since SKL
template <uint32_t G> struct BINDING_TABLE_STATE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 1;
    uint64_t SurfaceStatePointer = 0; // surface state offset

    void pack(uint32_t* dw) const { dw[0] = static_cast<uint32_t>(pk::a(SurfaceStatePointer, 6, 31)); }
};

// SKL vol 2d, BDW vol 2d, ICL vol 2d
template <uint32_t G> struct INTERFACE_DESCRIPTOR_DATA {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 8;
    static constexpr uint32_t FTZ = 0, SETBYKERNEL = 1;
    static constexpr uint32_t MULTIPLE = 0, SINGLE = 1;
    static constexpr uint32_t NORMAL_PRIORITY = 0, HIGH_PRIORITY = 1;
    static constexpr uint32_t IEEE754 = 0, ALTERNATE = 1;
    static constexpr uint32_t RTNE = 0, RU = 1, RD = 2, RTZ = 3;
    uint64_t KernelStartPointer = 0; // instruction base offset
    bool ThreadPreemptionDisable = false; // ICL
    uint32_t DenormMode = FTZ, SingleProgramFlow = MULTIPLE, ThreadPriority = NORMAL_PRIORITY, FloatingPointMode = IEEE754;
    bool IllegalOpcodeExceptionEnable = false, MaskStackExceptionEnable = false, SoftwareExceptionEnable = false;
    uint64_t SamplerStatePointer = 0; // dynamic state offset
    uint32_t SamplerCount = 0;
    uint64_t BindingTablePointer = 0; // surface state offset
    uint32_t BindingTableEntryCount = 0;
    uint32_t ConstantURBEntryReadLength = 0, ConstantURBEntryReadOffset = 0;
    uint32_t RoundingMode = RTNE;
    bool BarrierEnable = false;
    uint32_t SharedLocalMemorySize = 0; // BDW: 4 KB blocks, a power of two
    bool GlobalBarrierEnable = false;   // SKL
    uint32_t NumberofThreadsinGPGPUThreadGroup = 0;
    uint32_t CrossThreadConstantDataReadLength = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        put64(dw, a(KernelStartPointer, 6, 47));
        dw[2] = static_cast<uint32_t>(u(DenormMode, 19, 19) | u(SingleProgramFlow, 18, 18) | u(ThreadPriority, 17, 17) |
                                      u(FloatingPointMode, 16, 16) | u(IllegalOpcodeExceptionEnable, 13, 13) |
                                      u(MaskStackExceptionEnable, 11, 11) | u(SoftwareExceptionEnable, 7, 7));
        dw[3] = static_cast<uint32_t>(a(SamplerStatePointer, 5, 31) | u(SamplerCount, 2, 4));
        dw[4] = static_cast<uint32_t>(a(BindingTablePointer, 5, 15) | u(BindingTableEntryCount, 0, 4));
        dw[5] = static_cast<uint32_t>(u(ConstantURBEntryReadLength, 16, 31) | u(ConstantURBEntryReadOffset, 0, 15));
        dw[6] = static_cast<uint32_t>(u(RoundingMode, 22, 23) | u(BarrierEnable, 21, 21) | u(SharedLocalMemorySize, 16, 20) |
                                      u(NumberofThreadsinGPGPUThreadGroup, 0, 9));
        dw[7] = static_cast<uint32_t>(u(CrossThreadConstantDataReadLength, 0, 7));
        if constexpr (G == 90) dw[6] |= static_cast<uint32_t>(u(GlobalBarrierEnable, 15, 15));
        if constexpr (G >= 110) dw[2] |= static_cast<uint32_t>(u(ThreadPreemptionDisable, 20, 20));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a; ICL drops the scoreboard and slice disable
template <uint32_t G> struct MEDIA_VFE_STATE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 9, kBias = 2;
    static constexpr uint32_t STALLING = 0, NON_STALLING = 1;
    static constexpr uint32_t LEAST_LOADED = 0, COLOR_LSB = 1;
    uint32_t DWordLength = kLength - kBias;
    uint64_t ScratchSpaceBasePointer = 0; // general state offset
    uint32_t StackSize = 0, PerThreadScratchSpace = 0;
    uint32_t MaximumNumberofThreads = 0, NumberofURBEntries = 0;
    bool ResetGatewayTimer = false;                           // BDW, SKL
    bool BypassGatewayControl = false;                        // BDW
    bool DisableSlice0Subslice2 = false;                      // ICL
    uint32_t DispatchLoadBalance = LEAST_LOADED;              // ICL
    uint32_t SliceDisable = 0;                                // BDW, SKL
    uint32_t MaximumNumberofDualSubslices = 0;                // ICL
    uint32_t URBEntryAllocationSize = 0, CURBEAllocationSize = 0;
    bool ScoreboardEnable = false;                            // BDW, SKL: scoreboard to the deltas
    uint32_t ScoreboardType = STALLING, ScoreboardMask = 0;
    int32_t ScoreboardDeltaX[8] = {}, ScoreboardDeltaY[8] = {}; // Scoreboard n Delta X / Y

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(2, 0, 0, static_cast<uint32_t>(u(DWordLength, 0, 15)));
        put64(dw + 1, a(ScratchSpaceBasePointer, 10, 47) | u(StackSize, 4, 7) | u(PerThreadScratchSpace, 0, 3));
        dw[3] = static_cast<uint32_t>(u(MaximumNumberofThreads, 16, 31) | u(NumberofURBEntries, 8, 15));
        dw[4] = 0;
        dw[5] = static_cast<uint32_t>(u(URBEntryAllocationSize, 16, 31) | u(CURBEAllocationSize, 0, 15));
        dw[6] = dw[7] = dw[8] = 0;
        if constexpr (G <= 90) {
            dw[3] |= static_cast<uint32_t>(u(ResetGatewayTimer, 7, 7));
            dw[4] = static_cast<uint32_t>(u(SliceDisable, 0, 1));
            dw[6] = static_cast<uint32_t>(u(ScoreboardEnable, 31, 31) | u(ScoreboardType, 30, 30) | u(ScoreboardMask, 0, 7));
            for (uint32_t n = 0; n < 8; ++n)
                dw[7 + n / 4] |= static_cast<uint32_t>(s(ScoreboardDeltaY[n], 8 * (n % 4) + 4, 8 * (n % 4) + 7) |
                                                       s(ScoreboardDeltaX[n], 8 * (n % 4), 8 * (n % 4) + 3));
        }
        if constexpr (G == 80) dw[3] |= static_cast<uint32_t>(u(BypassGatewayControl, 6, 6));
        if constexpr (G >= 110) {
            dw[3] |= static_cast<uint32_t>(u(DisableSlice0Subslice2, 6, 6) | u(DispatchLoadBalance, 2, 2));
            dw[4] = static_cast<uint32_t>(u(MaximumNumberofDualSubslices, 0, 7));
        }
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a
template <uint32_t G> struct MEDIA_CURBE_LOAD {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 4, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t CURBETotalDataLength = 0; // bytes
    uint64_t CURBEDataStartAddress = 0; // dynamic state offset

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(2, 0, 1, static_cast<uint32_t>(u(DWordLength, 0, 15)));
        dw[1] = 0;
        dw[2] = static_cast<uint32_t>(u(CURBETotalDataLength, 0, 16));
        dw[3] = static_cast<uint32_t>(a(CURBEDataStartAddress, 0, 31));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a
template <uint32_t G> struct MEDIA_INTERFACE_DESCRIPTOR_LOAD {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 4, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t InterfaceDescriptorTotalLength = 0; // bytes
    uint64_t InterfaceDescriptorDataStartAddress = 0; // dynamic state offset

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(2, 0, 2, static_cast<uint32_t>(u(DWordLength, 0, 15)));
        dw[1] = 0;
        dw[2] = static_cast<uint32_t>(u(InterfaceDescriptorTotalLength, 0, 16));
        dw[3] = static_cast<uint32_t>(a(InterfaceDescriptorDataStartAddress, 0, 31));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a; ICL has no Watermark Required
template <uint32_t G> struct MEDIA_STATE_FLUSH {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    bool FlushtoGO = false;
    bool WatermarkRequired = false;
    uint32_t InterfaceDescriptorOffset = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(2, 0, 4, static_cast<uint32_t>(u(DWordLength, 0, 15)));
        dw[1] = static_cast<uint32_t>(u(FlushtoGO, 7, 7) | u(InterfaceDescriptorOffset, 0, 5));
        if constexpr (G <= 90) dw[1] |= static_cast<uint32_t>(u(WatermarkRequired, 6, 6));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a; BDW takes a byte address for the indirect data, SKL+ a 64-byte aligned offset
template <uint32_t G> struct GPGPU_WALKER {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 15, kBias = 2;
    static constexpr uint32_t SIMD8 = 0, SIMD16 = 1, SIMD32 = 2;
    uint32_t DWordLength = kLength - kBias;
    bool IndirectParameterEnable = false, PredicateEnable = false;
    uint32_t InterfaceDescriptorOffset = 0;
    uint32_t IndirectDataLength = 0; // bytes
    uint64_t IndirectDataStartAddress = 0;
    uint32_t SIMDSize = SIMD8;
    uint32_t ThreadDepthCounterMaximum = 0, ThreadHeightCounterMaximum = 0, ThreadWidthCounterMaximum = 0;
    uint32_t ThreadGroupIDStartingX = 0, ThreadGroupIDXDimension = 0;
    uint32_t ThreadGroupIDStartingY = 0, ThreadGroupIDYDimension = 0;
    uint32_t ThreadGroupIDStartingResumeZ = 0, ThreadGroupIDZDimension = 0;
    uint32_t RightExecutionMask = 0, BottomExecutionMask = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(2, 1, 5, static_cast<uint32_t>(u(IndirectParameterEnable, 10, 10) | u(PredicateEnable, 8, 8) |
                                                         u(DWordLength, 0, 7)));
        dw[1] = static_cast<uint32_t>(u(InterfaceDescriptorOffset, 0, 5));
        dw[2] = static_cast<uint32_t>(u(IndirectDataLength, 0, 16));
        dw[3] = static_cast<uint32_t>(a(IndirectDataStartAddress, G == 80 ? 0 : 6, 31));
        dw[4] = static_cast<uint32_t>(u(SIMDSize, 30, 31) | u(ThreadDepthCounterMaximum, 16, 21) |
                                      u(ThreadHeightCounterMaximum, 8, 13) | u(ThreadWidthCounterMaximum, 0, 5));
        dw[5] = ThreadGroupIDStartingX, dw[6] = 0, dw[7] = ThreadGroupIDXDimension;
        dw[8] = ThreadGroupIDStartingY, dw[9] = 0, dw[10] = ThreadGroupIDYDimension;
        dw[11] = ThreadGroupIDStartingResumeZ, dw[12] = ThreadGroupIDZDimension;
        dw[13] = RightExecutionMask, dw[14] = BottomExecutionMask;
    }
};

} // namespace fb::gen8::gx
