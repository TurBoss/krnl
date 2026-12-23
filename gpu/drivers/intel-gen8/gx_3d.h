// Intel Gen8 to Gen11 3D pipeline packers: shader stages, stream output, rasterizer, pixel, depth and vertex fetch
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Written from BDW vol 2b/2d, SKL vol 2a/2d and ICL vol 2a/2d. ICL keeps most layouts in <NAME>_BODY (vol 2d),
// one dword behind the header.

#pragma once

#include <stdint.h>

#include "gx.h"

namespace fb::gen8::gx {

namespace detail3d {
// Scratch Space Base Pointer and Per-Thread Scratch Space share a qword; ICL limits the pointer to 32 bits
template <uint32_t G> inline uint64_t scratch(uint64_t base, uint32_t per_thread) {
    return pk::a(base, 10, G >= 110 ? 31 : 63) | pk::u(per_thread, 0, 3);
}
} // namespace detail3d

// SKL vol 2a, BDW vol 2b 3DSTATE_VS; ICL 3DSTATE_VS_BODY (vol 2d)
template <uint32_t G> struct T3DSTATE_VS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 9, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t KernelStartPointer = 0;
    bool SingleVertexDispatch = false;
    bool VectorMaskEnable = false;
    uint32_t SamplerCount = 0;
    uint32_t BindingTableEntryCount = 0;
    uint32_t ThreadDispatchPriority = 0;
    uint32_t FloatingPointMode = 0;
    bool IllegalOpcodeExceptionEnable = false;
    bool AccessesUAV = false;
    bool SoftwareExceptionEnable = false;
    uint64_t ScratchSpaceBasePointer = 0;
    uint32_t PerThreadScratchSpace = 0;
    uint32_t DispatchGRFStartRegisterForURBData = 0;
    uint32_t VertexURBEntryReadLength = 0;
    uint32_t VertexURBEntryReadOffset = 0;
    uint32_t MaximumNumberofThreads = 0; // U9-1, ICL U10-1
    bool StatisticsEnable = false;
    bool SIMD8SingleInstanceDispatchEnable = false; // ICL
    bool SIMD8DispatchEnable = false;
    bool VertexCacheDisable = false;
    bool Enable = false;
    uint32_t VertexURBEntryOutputReadOffset = 0;
    uint32_t VertexURBEntryOutputLength = 0;
    uint32_t UserClipDistanceClipTestEnableBitmask = 0;
    uint32_t UserClipDistanceCullTestEnableBitmask = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x10, DWordLength);
        put64(dw + 1, a(KernelStartPointer, 6, 63));
        dw[3] = static_cast<uint32_t>(u(SingleVertexDispatch, 31, 31) | u(VectorMaskEnable, 30, 30) | u(SamplerCount, 27, 29) |
                                      u(BindingTableEntryCount, 18, 25) | u(ThreadDispatchPriority, 17, 17) |
                                      u(FloatingPointMode, 16, 16) | u(IllegalOpcodeExceptionEnable, 13, 13) |
                                      u(AccessesUAV, 12, 12) | u(SoftwareExceptionEnable, 7, 7));
        put64(dw + 4, detail3d::scratch<G>(ScratchSpaceBasePointer, PerThreadScratchSpace));
        dw[6] = static_cast<uint32_t>(u(DispatchGRFStartRegisterForURBData, 20, 24) | u(VertexURBEntryReadLength, 11, 16) |
                                      u(VertexURBEntryReadOffset, 4, 9));
        dw[7] = static_cast<uint32_t>(u(StatisticsEnable, 10, 10) | u(SIMD8DispatchEnable, 2, 2) | u(VertexCacheDisable, 1, 1) |
                                      u(Enable, 0, 0));
        if constexpr (G >= 110)
            dw[7] |= static_cast<uint32_t>(u(MaximumNumberofThreads, 22, 31) | u(SIMD8SingleInstanceDispatchEnable, 9, 9));
        else
            dw[7] |= static_cast<uint32_t>(u(MaximumNumberofThreads, 23, 31));
        dw[8] = static_cast<uint32_t>(u(VertexURBEntryOutputReadOffset, 21, 26) | u(VertexURBEntryOutputLength, 16, 20) |
                                      u(UserClipDistanceClipTestEnableBitmask, 8, 15) | u(UserClipDistanceCullTestEnableBitmask, 0, 7));
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_HS; ICL 3DSTATE_HS_BODY (vol 2d)
template <uint32_t G> struct T3DSTATE_HS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 9, kBias = 2;
    static constexpr uint32_t DISPATCH_MODE_SINGLE_PATCH = 0, DISPATCH_MODE_DUAL_PATCH = 1, DISPATCH_MODE_8_PATCH = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t SamplerCount = 0;
    uint32_t BindingTableEntryCount = 0;
    uint32_t ThreadDispatchPriority = 0;
    uint32_t FloatingPointMode = 0;
    bool IllegalOpcodeExceptionEnable = false;
    bool SoftwareExceptionEnable = false;
    bool Enable = false;
    bool StatisticsEnable = false;
    uint32_t MaximumNumberofThreads = 0; // U9-1
    uint32_t InstanceCount = 0;
    uint64_t KernelStartPointer = 0;
    uint64_t ScratchSpaceBasePointer = 0;
    uint32_t PerThreadScratchSpace = 0;
    uint32_t DispatchGRFStartRegisterForURBData5 = 0; // ICL: bit 5 of the start register
    bool SingleProgramFlow = false;
    bool VectorMaskEnable = false;
    bool AccessesUAV = false;
    bool IncludeVertexHandles = false;
    uint32_t DispatchGRFStartRegisterForURBData = 0;
    uint32_t DispatchMode = DISPATCH_MODE_SINGLE_PATCH; // SKL+, DUAL_PATCH not on ICL
    uint32_t VertexURBEntryReadLength = 0;
    uint32_t VertexURBEntryReadOffset = 0;
    bool IncludePrimitiveID = false; // SKL+

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x1b, DWordLength);
        dw[1] = static_cast<uint32_t>(u(SamplerCount, 27, 29) | u(BindingTableEntryCount, 18, 25) | u(ThreadDispatchPriority, 17, 17) |
                                      u(FloatingPointMode, 16, 16) | u(IllegalOpcodeExceptionEnable, 13, 13) |
                                      u(SoftwareExceptionEnable, 12, 12));
        dw[2] = static_cast<uint32_t>(u(Enable, 31, 31) | u(StatisticsEnable, 29, 29) | u(MaximumNumberofThreads, 8, 16) |
                                      u(InstanceCount, 0, 3));
        put64(dw + 3, a(KernelStartPointer, 6, 63));
        put64(dw + 5, detail3d::scratch<G>(ScratchSpaceBasePointer, PerThreadScratchSpace));
        dw[7] = static_cast<uint32_t>(u(SingleProgramFlow, 27, 27) | u(VectorMaskEnable, 26, 26) | u(AccessesUAV, 25, 25) |
                                      u(IncludeVertexHandles, 24, 24) | u(DispatchGRFStartRegisterForURBData, 19, 23) |
                                      u(VertexURBEntryReadLength, 11, 16) | u(VertexURBEntryReadOffset, 4, 9));
        if constexpr (G >= 90) dw[7] |= static_cast<uint32_t>(u(DispatchMode, 17, 18) | u(IncludePrimitiveID, 0, 0));
        if constexpr (G >= 110) dw[7] |= static_cast<uint32_t>(u(DispatchGRFStartRegisterForURBData5, 28, 28));
        dw[8] = 0; // reserved
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_DS; ICL 3DSTATE_DS_BODY (vol 2d)
template <uint32_t G> struct T3DSTATE_DS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = G >= 90 ? 11 : 9, kBias = 2; // SKL+ adds the DUAL_PATCH kernel
    static constexpr uint32_t DISPATCH_MODE_SIMD4X2 = 0, DISPATCH_MODE_SIMD8_SINGLE_PATCH = 1,
                              DISPATCH_MODE_SIMD8_SINGLE_OR_DUAL_PATCH = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t KernelStartPointer = 0;
    bool SingleDomainPointDispatch = false; // BDW
    bool VectorMaskEnable = false;
    uint32_t SamplerCount = 0;
    uint32_t BindingTableEntryCount = 0;
    uint32_t ThreadDispatchPriority = 0;
    uint32_t FloatingPointMode = 0;
    bool AccessesUAV = false;
    bool IllegalOpcodeExceptionEnable = false;
    bool SoftwareExceptionEnable = false;
    uint64_t ScratchSpaceBasePointer = 0;
    uint32_t PerThreadScratchSpace = 0;
    uint32_t DispatchGRFStartRegisterForURBData = 0;
    uint32_t PatchURBEntryReadLength = 0;
    uint32_t PatchURBEntryReadOffset = 0;
    uint32_t MaximumNumberofThreads = 0; // U9-1, ICL U10-1
    bool StatisticsEnable = false;
    bool SIMD8DispatchEnable = false; // BDW; SKL+ has DispatchMode there
    uint32_t DispatchMode = DISPATCH_MODE_SIMD4X2;
    bool ComputeWCoordinateEnable = false;
    bool CacheDisable = false;
    bool Enable = false;
    uint32_t VertexURBEntryOutputReadOffset = 0;
    uint32_t VertexURBEntryOutputLength = 0;
    uint32_t UserClipDistanceClipTestEnableBitmask = 0;
    uint32_t UserClipDistanceCullTestEnableBitmask = 0;
    uint64_t DUALPATCHKernelStartPointer = 0; // SKL+

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x1d, DWordLength);
        put64(dw + 1, a(KernelStartPointer, 6, 63));
        dw[3] = static_cast<uint32_t>(u(VectorMaskEnable, 30, 30) | u(SamplerCount, 27, 29) | u(BindingTableEntryCount, 18, 25) |
                                      u(ThreadDispatchPriority, 17, 17) | u(FloatingPointMode, 16, 16) | u(AccessesUAV, 14, 14) |
                                      u(IllegalOpcodeExceptionEnable, 13, 13) | u(SoftwareExceptionEnable, 7, 7));
        put64(dw + 4, detail3d::scratch<G>(ScratchSpaceBasePointer, PerThreadScratchSpace));
        dw[6] = static_cast<uint32_t>(u(DispatchGRFStartRegisterForURBData, 20, 24) | u(PatchURBEntryReadLength, 11, 17) |
                                      u(PatchURBEntryReadOffset, 4, 9));
        dw[7] = static_cast<uint32_t>(u(StatisticsEnable, 10, 10) | u(ComputeWCoordinateEnable, 2, 2) | u(CacheDisable, 1, 1) |
                                      u(Enable, 0, 0));
        dw[7] |= static_cast<uint32_t>(G >= 110 ? u(MaximumNumberofThreads, 21, 30) : u(MaximumNumberofThreads, 21, 29));
        if constexpr (G >= 90) {
            dw[7] |= static_cast<uint32_t>(u(DispatchMode, 3, 4));
            put64(dw + 9, a(DUALPATCHKernelStartPointer, 6, 63));
        } else {
            dw[3] |= static_cast<uint32_t>(u(SingleDomainPointDispatch, 31, 31));
            dw[7] |= static_cast<uint32_t>(u(SIMD8DispatchEnable, 3, 3));
        }
        dw[8] = static_cast<uint32_t>(u(VertexURBEntryOutputReadOffset, 21, 26) | u(VertexURBEntryOutputLength, 16, 20) |
                                      u(UserClipDistanceClipTestEnableBitmask, 8, 15) | u(UserClipDistanceCullTestEnableBitmask, 0, 7));
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_GS; ICL 3DSTATE_GS_BODY (vol 2d)
template <uint32_t G> struct T3DSTATE_GS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 10, kBias = 2;
    static constexpr uint32_t DISPATCH_MODE_SINGLE = 0, DISPATCH_MODE_DUAL_INSTANCE = 1, DISPATCH_MODE_DUAL_OBJECT = 2,
                              DISPATCH_MODE_SIMD8 = 3;
    static constexpr uint32_t LEADING = 0, TRAILING = 1;
    static constexpr uint32_t CUT = 0, SID = 1, GSCTL_CUT = CUT, GSCTL_SID = SID;
    uint32_t DWordLength = kLength - kBias;
    uint64_t KernelStartPointer = 0;
    bool SingleProgramFlow = false;
    bool VectorMaskEnable = false;
    uint32_t SamplerCount = 0;
    uint32_t BindingTableEntryCount = 0;
    uint32_t ThreadDispatchPriority = 0;
    uint32_t FloatingPointMode = 0;
    bool IllegalOpcodeExceptionEnable = false;
    bool AccessesUAV = false;
    bool MaskStackExceptionEnable = false;
    bool SoftwareExceptionEnable = false;
    uint32_t ExpectedVertexCount = 0;
    uint64_t ScratchSpaceBasePointer = 0;
    uint32_t PerThreadScratchSpace = 0;
    uint32_t DispatchGRFStartRegisterForURBData54 = 0; // ICL: bits 5:4 of the start register
    uint32_t OutputVertexSize = 0;
    uint32_t OutputTopology = 0;
    uint32_t VertexURBEntryReadLength = 0;
    bool IncludeVertexHandles = false;
    uint32_t VertexURBEntryReadOffset = 0;
    uint32_t DispatchGRFStartRegisterForURBData = 0;
    uint32_t MaximumNumberofThreads = 0; // BDW U8 in DW7, SKL+ U9-1 in DW8
    uint32_t ControlDataHeaderSize = 0;
    uint32_t InstanceControl = 0;
    uint32_t DispatchMode = DISPATCH_MODE_SINGLE;
    bool StatisticsEnable = false;
    uint32_t InvocationsIncrementValue = 0;
    bool IncludePrimitiveID = false;
    bool Hint = false;
    uint32_t ReorderMode = LEADING;
    bool DiscardAdjacency = false;
    bool Enable = false;
    uint32_t ControlDataFormat = CUT;
    bool StaticOutput = false;
    uint32_t StaticOutputVertexCount = 0;
    uint32_t VertexURBEntryOutputReadOffset = 0;
    uint32_t VertexURBEntryOutputLength = 0;
    uint32_t UserClipDistanceClipTestEnableBitmask = 0;
    uint32_t UserClipDistanceCullTestEnableBitmask = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x11, DWordLength);
        put64(dw + 1, a(KernelStartPointer, 6, 63));
        dw[3] = static_cast<uint32_t>(u(SingleProgramFlow, 31, 31) | u(VectorMaskEnable, 30, 30) | u(SamplerCount, 27, 29) |
                                      u(BindingTableEntryCount, 18, 25) | u(ThreadDispatchPriority, 17, 17) |
                                      u(FloatingPointMode, 16, 16) | u(IllegalOpcodeExceptionEnable, 13, 13) |
                                      u(AccessesUAV, 12, 12) | u(MaskStackExceptionEnable, 11, 11) |
                                      u(SoftwareExceptionEnable, 7, 7) | u(ExpectedVertexCount, 0, 5));
        put64(dw + 4, detail3d::scratch<G>(ScratchSpaceBasePointer, PerThreadScratchSpace));
        dw[6] = static_cast<uint32_t>(u(OutputVertexSize, 23, 28) | u(OutputTopology, 17, 22) | u(VertexURBEntryReadLength, 11, 16) |
                                      u(IncludeVertexHandles, 10, 10) | u(VertexURBEntryReadOffset, 4, 9) |
                                      u(DispatchGRFStartRegisterForURBData, 0, 3));
        if constexpr (G >= 110) dw[6] |= static_cast<uint32_t>(u(DispatchGRFStartRegisterForURBData54, 29, 30));
        dw[7] = static_cast<uint32_t>(u(ControlDataHeaderSize, 20, 23) | u(InstanceControl, 15, 19) | u(DispatchMode, 11, 12) |
                                      u(StatisticsEnable, 10, 10) | u(InvocationsIncrementValue, 5, 9) |
                                      u(IncludePrimitiveID, 4, 4) | u(Hint, 3, 3) | u(ReorderMode, 2, 2) |
                                      u(DiscardAdjacency, 1, 1) | u(Enable, 0, 0));
        dw[8] = static_cast<uint32_t>(u(ControlDataFormat, 31, 31) | u(StaticOutput, 30, 30) | u(StaticOutputVertexCount, 16, 26));
        if constexpr (G >= 90) dw[8] |= static_cast<uint32_t>(u(MaximumNumberofThreads, 0, 8));
        else dw[7] |= static_cast<uint32_t>(u(MaximumNumberofThreads, 24, 31));
        dw[9] = static_cast<uint32_t>(u(VertexURBEntryOutputReadOffset, 21, 26) | u(VertexURBEntryOutputLength, 16, 20) |
                                      u(UserClipDistanceClipTestEnableBitmask, 8, 15) | u(UserClipDistanceCullTestEnableBitmask, 0, 7));
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_TE; ICL 3DSTATE_TE_BODY (vol 2d)
template <uint32_t G> struct T3DSTATE_TE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 4, kBias = 2;
    static constexpr uint32_t INTEGER = 0, ODD_FRACTIONAL = 1, EVEN_FRACTIONAL = 2;
    static constexpr uint32_t OUTPUT_POINT = 0, OUTPUT_LINE = 1, OUTPUT_TRI_CW = 2, OUTPUT_TRI_CCW = 3;
    static constexpr uint32_t QUAD = 0, TRI = 1, ISOLINE = 2;
    static constexpr uint32_t HW_TESS = 0;
    uint32_t DWordLength = kLength - kBias;
    uint32_t Partitioning = INTEGER;
    uint32_t OutputTopology = OUTPUT_POINT;
    uint32_t TEDomain = QUAD;
    uint32_t TEMode = HW_TESS;
    bool TEEnable = false;
    float MaximumTessellationFactorOdd = 0.0f;
    float MaximumTessellationFactorNotOdd = 0.0f;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x1c, DWordLength);
        dw[1] = static_cast<uint32_t>(u(Partitioning, 12, 13) | u(OutputTopology, 8, 9) | u(TEDomain, 4, 5) | u(TEMode, 1, 2) |
                                      u(TEEnable, 0, 0));
        dw[2] = static_cast<uint32_t>(f(MaximumTessellationFactorOdd, 0));
        dw[3] = static_cast<uint32_t>(f(MaximumTessellationFactorNotOdd, 0));
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_STREAMOUT; ICL 3DSTATE_STREAMOUT_BODY (vol 2d)
template <uint32_t G> struct T3DSTATE_STREAMOUT {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 5, kBias = 2;
    static constexpr uint32_t LEADING = 0, TRAILING = 1;
    static constexpr uint32_t Normal = 0, Force_Off = 2, Force_on = 3;
    uint32_t DWordLength = kLength - kBias;
    bool SOFunctionEnable = false;
    bool RenderingDisable = false; // API Rendering Disable
    uint32_t RenderStreamSelect = 0;
    uint32_t ReorderMode = LEADING;
    bool SOStatisticsEnable = false;
    uint32_t ForceRendering = Normal;
    bool Stream0VertexReadOffset = false, Stream1VertexReadOffset = false;
    bool Stream2VertexReadOffset = false, Stream3VertexReadOffset = false;
    uint32_t Stream0VertexReadLength = 0, Stream1VertexReadLength = 0, Stream2VertexReadLength = 0, Stream3VertexReadLength = 0;
    uint32_t Buffer0SurfacePitch = 0, Buffer1SurfacePitch = 0, Buffer2SurfacePitch = 0, Buffer3SurfacePitch = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x1e, DWordLength);
        dw[1] = static_cast<uint32_t>(u(SOFunctionEnable, 31, 31) | u(RenderingDisable, 30, 30) | u(RenderStreamSelect, 27, 28) |
                                      u(ReorderMode, 26, 26) | u(SOStatisticsEnable, 25, 25) | u(ForceRendering, 23, 24));
        dw[2] = static_cast<uint32_t>(u(Stream3VertexReadOffset, 29, 29) | u(Stream3VertexReadLength, 24, 28) |
                                      u(Stream2VertexReadOffset, 21, 21) | u(Stream2VertexReadLength, 16, 20) |
                                      u(Stream1VertexReadOffset, 13, 13) | u(Stream1VertexReadLength, 8, 12) |
                                      u(Stream0VertexReadOffset, 5, 5) | u(Stream0VertexReadLength, 0, 4));
        dw[3] = static_cast<uint32_t>(u(Buffer1SurfacePitch, 16, 27) | u(Buffer0SurfacePitch, 0, 11));
        dw[4] = static_cast<uint32_t>(u(Buffer3SurfacePitch, 16, 27) | u(Buffer2SurfacePitch, 0, 11));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a 3DSTATE_SO_BUFFER; addresses are 48 bits before ICL
template <uint32_t G> struct T3DSTATE_SO_BUFFER {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 8, kBias = 2;
    static constexpr uint32_t kAddrHi = G >= 110 ? 63 : 47;
    uint32_t DWordLength = kLength - kBias;
    bool SOBufferEnable = false;
    uint32_t SOBufferIndex = 0;
    uint32_t MOCS = 0;
    bool StreamOffsetWriteEnable = false;
    bool StreamOutputBufferOffsetAddressEnable = false;
    uint64_t SurfaceBaseAddress = 0;
    uint32_t SurfaceSize = 0; // U30-1 in dwords
    uint64_t StreamOutputBufferOffsetAddress = 0;
    uint32_t StreamOffset = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 1, 0x18, DWordLength);
        dw[1] = static_cast<uint32_t>(u(SOBufferEnable, 31, 31) | u(SOBufferIndex, 29, 30) | u(MOCS, 22, 28) |
                                      u(StreamOffsetWriteEnable, 21, 21) | u(StreamOutputBufferOffsetAddressEnable, 20, 20));
        put64(dw + 2, a(SurfaceBaseAddress, 2, kAddrHi));
        dw[4] = static_cast<uint32_t>(u(SurfaceSize, 0, 29));
        put64(dw + 5, a(StreamOutputBufferOffsetAddress, 2, kAddrHi));
        dw[7] = StreamOffset;
    }
};

// SKL vol 2d, BDW vol 2d SO_DECL: 16 bits, bits() gives them
template <uint32_t G> struct SO_DECL {
    static_assert(kGen<G>);
    uint32_t OutputBufferSlot = 0;
    bool HoleFlag = false;
    uint32_t RegisterIndex = 0;
    uint32_t ComponentMask = 0;

    uint32_t bits() const {
        using namespace pk;
        return static_cast<uint32_t>(u(OutputBufferSlot, 12, 13) | u(HoleFlag, 11, 11) | u(RegisterIndex, 4, 9) | u(ComponentMask, 0, 3));
    }
};

// SKL vol 2d, BDW vol 2d SO_DECL_ENTRY: the declarations of entry n of all four streams
template <uint32_t G> struct SO_DECL_ENTRY {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2;
    SO_DECL<G> Stream0Decl, Stream1Decl, Stream2Decl, Stream3Decl;

    void pack(uint32_t* dw) const {
        dw[0] = Stream0Decl.bits() | Stream1Decl.bits() << 16;
        dw[1] = Stream2Decl.bits() | Stream3Decl.bits() << 16;
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a 3DSTATE_SO_DECL_LIST: fixed part, SO_DECL_ENTRY structures follow
template <uint32_t G> struct T3DSTATE_SO_DECL_LIST {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 3, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t StreamtoBufferSelects0 = 0, StreamtoBufferSelects1 = 0, StreamtoBufferSelects2 = 0, StreamtoBufferSelects3 = 0;
    uint32_t NumEntries0 = 0, NumEntries1 = 0, NumEntries2 = 0, NumEntries3 = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 1, 0x17, DWordLength);
        dw[1] = static_cast<uint32_t>(u(StreamtoBufferSelects3, 12, 15) | u(StreamtoBufferSelects2, 8, 11) |
                                      u(StreamtoBufferSelects1, 4, 7) | u(StreamtoBufferSelects0, 0, 3));
        dw[2] = static_cast<uint32_t>(u(NumEntries3, 24, 31) | u(NumEntries2, 16, 23) | u(NumEntries1, 8, 15) | u(NumEntries0, 0, 7));
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_SF; ICL 3DSTATE_SF_BODY (vol 2d). Line Width: BDW U3.7 in DW2, SKL+ U11.7 in DW1
template <uint32_t G> struct T3DSTATE_SF {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 4, kBias = 2;
    static constexpr uint32_t _05pixels = 0, _10pixels = 1, _20pixels = 2, _40pixels = 3;
    static constexpr uint32_t AALINEDISTANCE_TRUE = 1;
    static constexpr uint32_t Vertex_8Bit = 0, Vertex_4Bit = 1;
    static constexpr uint32_t Vertex = 0, State = 1;
    uint32_t DWordLength = kLength - kBias;
    float LineWidth = 0.0f;
    bool LegacyGlobalDepthBiasEnable = false;
    bool StatisticsEnable = false;
    bool ViewportTransformEnable = false;
    uint32_t LineEndCapAntialiasingRegionWidth = _05pixels;
    bool LastPixelEnable = false;
    uint32_t TriangleStripListProvokingVertexSelect = 0;
    uint32_t LineStripListProvokingVertexSelect = 0;
    uint32_t TriangleFanProvokingVertexSelect = 0;
    uint32_t AALineDistanceMode = 0;
    bool SmoothPointEnable = false;
    uint32_t VertexSubPixelPrecisionSelect = Vertex_8Bit;
    uint32_t PointWidthSource = Vertex;
    float PointWidth = 0.0f; // U8.3

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x13, DWordLength);
        dw[1] = static_cast<uint32_t>(u(LegacyGlobalDepthBiasEnable, 11, 11) | u(StatisticsEnable, 10, 10) |
                                      u(ViewportTransformEnable, 1, 1));
        dw[2] = static_cast<uint32_t>(u(LineEndCapAntialiasingRegionWidth, 16, 17));
        if constexpr (G >= 90) dw[1] |= static_cast<uint32_t>(uf(LineWidth, 12, 29, 7));
        else dw[2] |= static_cast<uint32_t>(uf(LineWidth, 18, 27, 7));
        dw[3] = static_cast<uint32_t>(u(LastPixelEnable, 31, 31) | u(TriangleStripListProvokingVertexSelect, 29, 30) |
                                      u(LineStripListProvokingVertexSelect, 27, 28) | u(TriangleFanProvokingVertexSelect, 25, 26) |
                                      u(AALineDistanceMode, 14, 14) | u(SmoothPointEnable, 13, 13) |
                                      u(VertexSubPixelPrecisionSelect, 12, 12) | u(PointWidthSource, 11, 11) |
                                      uf(PointWidth, 0, 10, 3));
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_RASTER; ICL 3DSTATE_RASTER_BODY (vol 2d). BDW has one Z clip test bit, SKL+ near and far
template <uint32_t G> struct T3DSTATE_RASTER {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 5, kBias = 2;
    static constexpr uint32_t API_DX9_OGL = 0, API_DX10_0 = 1, API_DX10_1 = 2;
    static constexpr uint32_t Clockwise = 0, CounterClockwise = 1;
    static constexpr uint32_t NUMRASTSAMPLES_0 = 0, NUMRASTSAMPLES_1 = 1, NUMRASTSAMPLES_2 = 2, NUMRASTSAMPLES_4 = 3,
                              NUMRASTSAMPLES_8 = 4, NUMRASTSAMPLES_16 = 5;
    static constexpr uint32_t CULLMODE_BOTH = 0, CULLMODE_NONE = 1, CULLMODE_FRONT = 2, CULLMODE_BACK = 3;
    static constexpr uint32_t MSRASTMODE_OFF_PIXEL = 0, MSRASTMODE_OFF_PATTERN = 1, MSRASTMODE_ON_PIXEL = 2,
                              MSRASTMODE_ON_PATTERN = 3;
    static constexpr uint32_t FILL_MODE_SOLID = 0, FILL_MODE_WIREFRAME = 1, FILL_MODE_POINT = 2;
    uint32_t DWordLength = kLength - kBias;
    bool ViewportZFarClipTestEnable = false;      // SKL+
    bool ConservativeRasterizationEnable = false; // SKL+
    uint32_t APIMode = API_DX9_OGL;
    uint32_t FrontWinding = Clockwise;
    uint32_t ForcedSampleCount = NUMRASTSAMPLES_0;
    uint32_t CullMode = CULLMODE_BOTH;
    bool ForceMultisampling = false;
    bool SmoothPointEnable = false;
    bool DXMultisampleRasterizationEnable = false;
    uint32_t DXMultisampleRasterizationMode = MSRASTMODE_OFF_PIXEL;
    bool GlobalDepthOffsetEnableSolid = false;
    bool GlobalDepthOffsetEnableWireframe = false;
    bool GlobalDepthOffsetEnablePoint = false;
    uint32_t FrontFaceFillMode = FILL_MODE_SOLID;
    uint32_t BackFaceFillMode = FILL_MODE_SOLID;
    bool AntialiasingEnable = false;
    bool ScissorRectangleEnable = false;
    bool ViewportZClipTestEnable = false;     // BDW
    bool ViewportZNearClipTestEnable = false; // SKL+
    float GlobalDepthOffsetConstant = 0.0f;
    float GlobalDepthOffsetScale = 0.0f;
    float GlobalDepthOffsetClamp = 0.0f;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x50, DWordLength);
        dw[1] = static_cast<uint32_t>(u(APIMode, 22, 23) | u(FrontWinding, 21, 21) | u(ForcedSampleCount, 18, 20) |
                                      u(CullMode, 16, 17) | u(ForceMultisampling, 14, 14) | u(SmoothPointEnable, 13, 13) |
                                      u(DXMultisampleRasterizationEnable, 12, 12) | u(DXMultisampleRasterizationMode, 10, 11) |
                                      u(GlobalDepthOffsetEnableSolid, 9, 9) | u(GlobalDepthOffsetEnableWireframe, 8, 8) |
                                      u(GlobalDepthOffsetEnablePoint, 7, 7) | u(FrontFaceFillMode, 5, 6) |
                                      u(BackFaceFillMode, 3, 4) | u(AntialiasingEnable, 2, 2) | u(ScissorRectangleEnable, 1, 1));
        if constexpr (G >= 90)
            dw[1] |= static_cast<uint32_t>(u(ViewportZFarClipTestEnable, 26, 26) | u(ConservativeRasterizationEnable, 24, 24) |
                                           u(ViewportZNearClipTestEnable, 0, 0));
        else
            dw[1] |= static_cast<uint32_t>(u(ViewportZClipTestEnable, 0, 0));
        dw[2] = static_cast<uint32_t>(f(GlobalDepthOffsetConstant, 0));
        dw[3] = static_cast<uint32_t>(f(GlobalDepthOffsetScale, 0));
        dw[4] = static_cast<uint32_t>(f(GlobalDepthOffsetClamp, 0));
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_SBE; ICL 3DSTATE_SBE_BODY (vol 2d). SKL+ adds the active component formats
template <uint32_t G> struct T3DSTATE_SBE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = G >= 90 ? 6 : 4, kBias = 2;
    static constexpr uint32_t UPPERLEFT = 0, LOWERLEFT = 1;
    static constexpr uint32_t ACTIVE_COMPONENT_DISABLED = 0, ACTIVE_COMPONENT_XY = 1, ACTIVE_COMPONENT_XYZ = 2,
                              ACTIVE_COMPONENT_XYZW = 3;
    uint32_t DWordLength = kLength - kBias;
    bool ForceVertexURBEntryReadLength = false;
    bool ForceVertexURBEntryReadOffset = false;
    uint32_t NumberofSFOutputAttributes = 0;
    bool AttributeSwizzleEnable = false;
    uint32_t PointSpriteTextureCoordinateOrigin = UPPERLEFT;
    bool PrimitiveIDOverrideComponentW = false, PrimitiveIDOverrideComponentZ = false;
    bool PrimitiveIDOverrideComponentY = false, PrimitiveIDOverrideComponentX = false;
    uint32_t VertexURBEntryReadLength = 0;
    uint32_t VertexURBEntryReadOffset = 0;
    uint32_t PrimitiveIDOverrideAttributeSelect = 0;
    uint32_t PointSpriteTextureCoordinateEnable = 0;
    uint32_t ConstantInterpolationEnable = 0;
    uint32_t AttributeActiveComponentFormat[32] = {}; // SKL+

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x1f, DWordLength);
        dw[1] = static_cast<uint32_t>(u(ForceVertexURBEntryReadLength, 29, 29) | u(ForceVertexURBEntryReadOffset, 28, 28) |
                                      u(NumberofSFOutputAttributes, 22, 27) | u(AttributeSwizzleEnable, 21, 21) |
                                      u(PointSpriteTextureCoordinateOrigin, 20, 20) | u(PrimitiveIDOverrideComponentW, 19, 19) |
                                      u(PrimitiveIDOverrideComponentZ, 18, 18) | u(PrimitiveIDOverrideComponentY, 17, 17) |
                                      u(PrimitiveIDOverrideComponentX, 16, 16) | u(VertexURBEntryReadLength, 11, 15) |
                                      u(VertexURBEntryReadOffset, 5, 10) | u(PrimitiveIDOverrideAttributeSelect, 0, 4));
        dw[2] = PointSpriteTextureCoordinateEnable;
        dw[3] = ConstantInterpolationEnable;
        if constexpr (G >= 90) {
            dw[4] = dw[5] = 0;
            for (uint32_t i = 0; i < 32; ++i) dw[4 + i / 16] |= static_cast<uint32_t>(u(AttributeActiveComponentFormat[i], 2 * (i & 15), 2 * (i & 15) + 1));
        }
    }
};

// SKL vol 2d, BDW vol 2d SF_OUTPUT_ATTRIBUTE_DETAIL: 16 bits, bits() gives them
template <uint32_t G> struct SF_OUTPUT_ATTRIBUTE_DETAIL {
    static_assert(kGen<G>);
    static constexpr uint32_t CONST_0000 = 0, CONST_0001_FLOAT = 1, CONST_1111_FLOAT = 2, PRIM_ID = 3;
    static constexpr uint32_t INPUTATTR = 0, INPUTATTR_FACING = 1, INPUTATTR_W = 2, INPUTATTR_FACING_W = 3;
    bool ComponentOverrideW = false, ComponentOverrideZ = false, ComponentOverrideY = false, ComponentOverrideX = false;
    uint32_t SwizzleControlMode = 0; // only in Attribute[0]
    uint32_t ConstantSource = CONST_0000;
    uint32_t SwizzleSelect = INPUTATTR;
    uint32_t SourceAttribute = 0;

    uint32_t bits() const {
        using namespace pk;
        return static_cast<uint32_t>(u(ComponentOverrideW, 15, 15) | u(ComponentOverrideZ, 14, 14) | u(ComponentOverrideY, 13, 13) |
                                     u(ComponentOverrideX, 12, 12) | u(SwizzleControlMode, 11, 11) | u(ConstantSource, 9, 10) |
                                     u(SwizzleSelect, 6, 7) | u(SourceAttribute, 0, 4));
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_SBE_SWIZ; ICL 3DSTATE_SBE_SWIZ_BODY (vol 2d)
template <uint32_t G> struct T3DSTATE_SBE_SWIZ {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 11, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    SF_OUTPUT_ATTRIBUTE_DETAIL<G> Attribute[16];
    uint32_t AttributeWrapShortestEnables[16] = {}; // WRAP_SHORTEST_ENABLE: bit 0 X to bit 3 W

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x51, DWordLength);
        for (uint32_t i = 0; i < 8; ++i) dw[1 + i] = Attribute[2 * i].bits() | Attribute[2 * i + 1].bits() << 16;
        uint64_t w = 0;
        for (uint32_t i = 0; i < 16; ++i) w |= u(AttributeWrapShortestEnables[i], 4 * i, 4 * i + 3);
        put64(dw + 9, w);
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_WM; ICL 3DSTATE_WM_BODY (vol 2d)
template <uint32_t G> struct T3DSTATE_WM {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    static constexpr uint32_t EDSC_NORMAL = 0, EDSC_PSEXEC = 1, EDSC_PREPS = 2;
    static constexpr uint32_t Normal = 0, ForceOff = 1, ForceON = 2; // Force Thread Dispatch and Force Kill Pixel
    static constexpr uint32_t INTERP_PIXEL = 0, INTERP_CENTROID = 2, INTERP_SAMPLE = 3;
    static constexpr uint32_t _05pixels = 0, _10pixels = 1, _20pixels = 2, _40pixels = 3;
    static constexpr uint32_t RASTRULE_UPPER_LEFT = 0, RASTRULE_UPPER_RIGHT = 1;
    uint32_t DWordLength = kLength - kBias;
    bool StatisticsEnable = false;
    bool LegacyDepthBufferClearEnable = false;
    bool LegacyDepthBufferResolveEnable = false;
    bool LegacyHierarchicalDepthBufferResolveEnable = false;
    bool LegacyDiamondLineRasterization = false;
    uint32_t EarlyDepthStencilControl = EDSC_NORMAL;
    uint32_t ForceThreadDispatchEnable = Normal;
    uint32_t PositionZWInterpolationMode = INTERP_PIXEL;
    uint32_t BarycentricInterpolationMode = 0;
    uint32_t LineEndCapAntialiasingRegionWidth = _05pixels;
    uint32_t LineAntialiasingRegionWidth = _05pixels;
    bool PolygonStippleEnable = false;
    bool LineStippleEnable = false;
    uint32_t PointRasterizationRule = RASTRULE_UPPER_LEFT;
    uint32_t ForceKillPixelEnable = Normal;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x14, DWordLength);
        dw[1] = static_cast<uint32_t>(u(StatisticsEnable, 31, 31) | u(LegacyDepthBufferClearEnable, 30, 30) |
                                      u(LegacyDepthBufferResolveEnable, 28, 28) | u(LegacyHierarchicalDepthBufferResolveEnable, 27, 27) |
                                      u(LegacyDiamondLineRasterization, 26, 26) | u(EarlyDepthStencilControl, 21, 22) |
                                      u(ForceThreadDispatchEnable, 19, 20) | u(PositionZWInterpolationMode, 17, 18) |
                                      u(BarycentricInterpolationMode, 11, 16) | u(LineEndCapAntialiasingRegionWidth, 8, 9) |
                                      u(LineAntialiasingRegionWidth, 6, 7) | u(PolygonStippleEnable, 4, 4) |
                                      u(LineStippleEnable, 3, 3) | u(PointRasterizationRule, 2, 2) | u(ForceKillPixelEnable, 0, 1));
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_PS; ICL 3DSTATE_PS_BODY (vol 2d). BDW has a resolve enable bit, SKL+ a resolve type
template <uint32_t G> struct T3DSTATE_PS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 12, kBias = 2;
    static constexpr uint32_t FlushedtoZero = 0, Retained = 1;
    static constexpr uint32_t RTNE = 0, RU = 1, RD = 2, RTZ = 3;
    static constexpr uint32_t RESOLVE_DISABLED = 0, RESOLVE_PARTIAL = 1, RESOLVE_FULL = 3;
    static constexpr uint32_t POSOFFSET_NONE = 0, POSOFFSET_CENTROID = 2, POSOFFSET_SAMPLE = 3;
    uint32_t DWordLength = kLength - kBias;
    uint64_t KernelStartPointer0 = 0;
    bool SingleProgramFlow = false;
    bool VectorMaskEnable = false;
    uint32_t SamplerCount = 0;
    uint32_t SinglePrecisionDenormalMode = FlushedtoZero;
    uint32_t BindingTableEntryCount = 0;
    uint32_t ThreadDispatchPriority = 0;
    uint32_t FloatingPointMode = 0;
    uint32_t RoundingMode = RTNE;
    bool IllegalOpcodeExceptionEnable = false;
    bool MaskStackExceptionEnable = false;
    bool SoftwareExceptionEnable = false;
    uint64_t ScratchSpaceBasePointer = 0;
    uint32_t PerThreadScratchSpace = 0;
    uint32_t MaximumNumberofThreadsPerPSD = 0; // U8-1
    bool PushConstantEnable = false;
    bool RenderTargetFastClearEnable = false;
    bool RenderTargetResolveEnable = false; // BDW
    uint32_t RenderTargetResolveType = RESOLVE_DISABLED; // SKL+
    uint32_t PositionXYOffsetSelect = POSOFFSET_NONE;
    bool _32PixelDispatchEnable = false;
    bool _16PixelDispatchEnable = false;
    bool _8PixelDispatchEnable = false;
    uint32_t DispatchGRFStartRegisterForConstantSetupData0 = 0;
    uint32_t DispatchGRFStartRegisterForConstantSetupData1 = 0;
    uint32_t DispatchGRFStartRegisterForConstantSetupData2 = 0;
    uint64_t KernelStartPointer1 = 0;
    uint64_t KernelStartPointer2 = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x20, DWordLength);
        put64(dw + 1, a(KernelStartPointer0, 6, 63));
        dw[3] = static_cast<uint32_t>(u(SingleProgramFlow, 31, 31) | u(VectorMaskEnable, 30, 30) | u(SamplerCount, 27, 29) |
                                      u(SinglePrecisionDenormalMode, 26, 26) | u(BindingTableEntryCount, 18, 25) |
                                      u(ThreadDispatchPriority, 17, 17) | u(FloatingPointMode, 16, 16) | u(RoundingMode, 14, 15) |
                                      u(IllegalOpcodeExceptionEnable, 13, 13) | u(MaskStackExceptionEnable, 11, 11) |
                                      u(SoftwareExceptionEnable, 7, 7));
        put64(dw + 4, detail3d::scratch<G>(ScratchSpaceBasePointer, PerThreadScratchSpace));
        dw[6] = static_cast<uint32_t>(u(MaximumNumberofThreadsPerPSD, 23, 31) | u(PushConstantEnable, 11, 11) |
                                      u(RenderTargetFastClearEnable, 8, 8) | u(PositionXYOffsetSelect, 3, 4) |
                                      u(_32PixelDispatchEnable, 2, 2) | u(_16PixelDispatchEnable, 1, 1) | u(_8PixelDispatchEnable, 0, 0));
        dw[6] |= static_cast<uint32_t>(G >= 90 ? u(RenderTargetResolveType, 6, 7) : u(RenderTargetResolveEnable, 6, 6));
        dw[7] = static_cast<uint32_t>(u(DispatchGRFStartRegisterForConstantSetupData0, 16, 22) |
                                      u(DispatchGRFStartRegisterForConstantSetupData1, 8, 14) |
                                      u(DispatchGRFStartRegisterForConstantSetupData2, 0, 6));
        put64(dw + 8, a(KernelStartPointer1, 6, 63));
        put64(dw + 10, a(KernelStartPointer2, 6, 63));
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_PS_EXTRA; ICL 3DSTATE_PS_EXTRA_BODY (vol 2d). BDW has a coverage mask bit, SKL+ a mode
template <uint32_t G> struct T3DSTATE_PS_EXTRA {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    static constexpr uint32_t PSCDEPTH_OFF = 0, PSCDEPTH_ON = 1, PSCDEPTH_ON_GE = 2, PSCDEPTH_ON_LE = 3;
    static constexpr uint32_t ICMS_NONE = 0, ICMS_NORMAL = 1, ICMS_INNER_CONSERVATIVE = 2, ICMS_DEPTH_COVERAGE = 3;
    uint32_t DWordLength = kLength - kBias;
    bool PixelShaderValid = false; // not in the ICL text, so not packed there
    bool PixelShaderDoesnotwritetoRT = false;
    bool oMaskPresenttoRenderTarget = false;
    bool PixelShaderKillsPixel = false;
    uint32_t PixelShaderComputedDepthMode = PSCDEPTH_OFF;
    bool ForceComputedDepth = false;
    bool PixelShaderUsesSourceDepth = false;
    bool PixelShaderUsesSourceW = false;
    bool PixelShaderRequiresRequestedCoarsePixelShadingSize = false;     // ICL
    bool PixelShaderRequiresSourceDepthandorWPlaneCoefficients = false;  // ICL
    bool PixelShaderRequiresPerspectiveBaryPlaneCoefficients = false;    // ICL
    bool PixelShaderRequiresNonPerspectiveBaryPlaneCoefficients = false; // ICL
    bool PixelShaderRequiresSubpixelSampleOffsets = false;               // ICL
    bool AttributeEnable = false;
    bool PixelShaderDisablesAlphaToCoverage = false;
    bool PixelShaderIsPerSample = false;
    bool PixelShaderComputesStencil = false; // SKL+
    bool PixelShaderIsPerCoarsePixel = false; // ICL
    bool PixelShaderPullsBary = false;       // SKL+
    bool PixelShaderHasUAV = false;
    bool PixelShaderUsesInputCoverageMask = false; // BDW
    uint32_t InputCoverageMaskState = ICMS_NONE;   // SKL+

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x4f, DWordLength);
        dw[1] = static_cast<uint32_t>(u(PixelShaderDoesnotwritetoRT, 30, 30) | u(oMaskPresenttoRenderTarget, 29, 29) |
                                      u(PixelShaderKillsPixel, 28, 28) | u(PixelShaderComputedDepthMode, 26, 27) |
                                      u(ForceComputedDepth, 25, 25) | u(PixelShaderUsesSourceDepth, 24, 24) |
                                      u(PixelShaderUsesSourceW, 23, 23) | u(AttributeEnable, 8, 8) |
                                      u(PixelShaderDisablesAlphaToCoverage, 7, 7) | u(PixelShaderIsPerSample, 6, 6) |
                                      u(PixelShaderHasUAV, 2, 2));
        if constexpr (G < 110) dw[1] |= static_cast<uint32_t>(u(PixelShaderValid, 31, 31));
        if constexpr (G >= 90)
            dw[1] |= static_cast<uint32_t>(u(PixelShaderComputesStencil, 5, 5) | u(PixelShaderPullsBary, 3, 3) |
                                           u(InputCoverageMaskState, 0, 1));
        else
            dw[1] |= static_cast<uint32_t>(u(PixelShaderUsesInputCoverageMask, 1, 1));
        if constexpr (G >= 110)
            dw[1] |= static_cast<uint32_t>(u(PixelShaderRequiresRequestedCoarsePixelShadingSize, 22, 22) |
                                           u(PixelShaderRequiresSourceDepthandorWPlaneCoefficients, 21, 21) |
                                           u(PixelShaderRequiresPerspectiveBaryPlaneCoefficients, 20, 20) |
                                           u(PixelShaderRequiresNonPerspectiveBaryPlaneCoefficients, 19, 19) |
                                           u(PixelShaderRequiresSubpixelSampleOffsets, 18, 18) |
                                           u(PixelShaderIsPerCoarsePixel, 4, 4));
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_PS_BLEND; ICL 3DSTATE_PS_BLEND_BODY (vol 2d)
template <uint32_t G> struct T3DSTATE_PS_BLEND {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    bool AlphaToCoverageEnable = false;
    bool HasWriteableRT = false;
    bool ColorBufferBlendEnable = false;
    uint32_t SourceAlphaBlendFactor = 0; // 3D_Color_Buffer_Blend_Factor
    uint32_t DestinationAlphaBlendFactor = 0;
    uint32_t SourceBlendFactor = 0;
    uint32_t DestinationBlendFactor = 0;
    bool AlphaTestEnable = false;
    bool IndependentAlphaBlendEnable = false;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x4d, DWordLength);
        dw[1] = static_cast<uint32_t>(u(AlphaToCoverageEnable, 31, 31) | u(HasWriteableRT, 30, 30) | u(ColorBufferBlendEnable, 29, 29) |
                                      u(SourceAlphaBlendFactor, 24, 28) | u(DestinationAlphaBlendFactor, 19, 23) |
                                      u(SourceBlendFactor, 14, 18) | u(DestinationBlendFactor, 9, 13) | u(AlphaTestEnable, 8, 8) |
                                      u(IndependentAlphaBlendEnable, 7, 7));
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_WM_DEPTH_STENCIL; ICL 3DSTATE_WM_DEPTH_STENCIL_BODY (vol 2d). SKL+ adds the reference values
template <uint32_t G> struct T3DSTATE_WM_DEPTH_STENCIL {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = G >= 90 ? 4 : 3, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t StencilFailOp = 0, StencilPassDepthFailOp = 0, StencilPassDepthPassOp = 0; // 3D_Stencil_Operation
    uint32_t BackfaceStencilTestFunction = 0;                                          // 3D_Compare_Function
    uint32_t BackfaceStencilFailOp = 0, BackfaceStencilPassDepthFailOp = 0, BackfaceStencilPassDepthPassOp = 0;
    uint32_t StencilTestFunction = 0;
    uint32_t DepthTestFunction = 0;
    bool DoubleSidedStencilEnable = false;
    bool StencilTestEnable = false;
    bool StencilBufferWriteEnable = false;
    bool DepthTestEnable = false;
    bool DepthBufferWriteEnable = false;
    uint32_t StencilTestMask = 0, StencilWriteMask = 0, BackfaceStencilTestMask = 0, BackfaceStencilWriteMask = 0;
    uint32_t StencilReferenceValue = 0, BackfaceStencilReferenceValue = 0; // SKL+

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x4e, DWordLength);
        dw[1] = static_cast<uint32_t>(u(StencilFailOp, 29, 31) | u(StencilPassDepthFailOp, 26, 28) | u(StencilPassDepthPassOp, 23, 25) |
                                      u(BackfaceStencilTestFunction, 20, 22) | u(BackfaceStencilFailOp, 17, 19) |
                                      u(BackfaceStencilPassDepthFailOp, 14, 16) | u(BackfaceStencilPassDepthPassOp, 11, 13) |
                                      u(StencilTestFunction, 8, 10) | u(DepthTestFunction, 5, 7) |
                                      u(DoubleSidedStencilEnable, 4, 4) | u(StencilTestEnable, 3, 3) |
                                      u(StencilBufferWriteEnable, 2, 2) | u(DepthTestEnable, 1, 1) | u(DepthBufferWriteEnable, 0, 0));
        dw[2] = static_cast<uint32_t>(u(StencilTestMask, 24, 31) | u(StencilWriteMask, 16, 23) | u(BackfaceStencilTestMask, 8, 15) |
                                      u(BackfaceStencilWriteMask, 0, 7));
        if constexpr (G >= 90) dw[3] = static_cast<uint32_t>(u(StencilReferenceValue, 8, 15) | u(BackfaceStencilReferenceValue, 0, 7));
    }
};

// SKL vol 2a, BDW vol 2b 3DSTATE_WM_HZ_OP; ICL 3DSTATE_WM_HZ_OP_BODY (vol 2d)
template <uint32_t G> struct T3DSTATE_WM_HZ_OP {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 5, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    bool StencilBufferClearEnable = false;
    bool DepthBufferClearEnable = false;
    bool ScissorRectangleEnable = false;
    bool DepthBufferResolveEnable = false;
    bool HierarchicalDepthBufferResolveEnable = false;
    bool PixelPositionOffsetEnable = false;
    bool FullSurfaceDepthandStencilClear = false; // BDW: Full Surface Depth Clear
    uint32_t StencilClearValue = 0;
    uint32_t NumberofMultisamples = 0; // log2
    uint32_t ClearRectangleYMin = 0, ClearRectangleXMin = 0, ClearRectangleYMax = 0, ClearRectangleXMax = 0;
    uint32_t SampleMask = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x52, DWordLength);
        dw[1] = static_cast<uint32_t>(u(StencilBufferClearEnable, 31, 31) | u(DepthBufferClearEnable, 30, 30) |
                                      u(ScissorRectangleEnable, 29, 29) | u(DepthBufferResolveEnable, 28, 28) |
                                      u(HierarchicalDepthBufferResolveEnable, 27, 27) | u(PixelPositionOffsetEnable, 26, 26) |
                                      u(FullSurfaceDepthandStencilClear, 25, 25) | u(StencilClearValue, 16, 23) |
                                      u(NumberofMultisamples, 13, 15));
        dw[2] = static_cast<uint32_t>(u(ClearRectangleYMin, 16, 31) | u(ClearRectangleXMin, 0, 15));
        dw[3] = static_cast<uint32_t>(u(ClearRectangleYMax, 16, 31) | u(ClearRectangleXMax, 0, 15));
        dw[4] = static_cast<uint32_t>(u(SampleMask, 0, 15));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a 3DSTATE_DEPTH_BUFFER; SKL+ allow only 2D, CUBE and NULL
template <uint32_t G> struct T3DSTATE_DEPTH_BUFFER {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 8, kBias = 2;
    static constexpr uint32_t SURFTYPE_1D = 0, SURFTYPE_2D = 1, SURFTYPE_3D = 2, SURFTYPE_CUBE = 3, SURFTYPE_NULL = 7;
    static constexpr uint32_t D32_FLOAT = 1, D24_UNORM_X8_UINT = 3, D16_UNORM = 5;
    static constexpr uint32_t NONE = 0, TILEYF = 1, TILEYS = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t SurfaceType = SURFTYPE_1D;
    bool DepthWriteEnable = false;
    bool StencilWriteEnable = false;
    bool CornerTexelMode = false; // ICL
    bool HierarchicalDepthBufferEnable = false;
    uint32_t SurfaceFormat = 0;
    uint32_t SurfacePitch = 0; // U18-1 bytes
    uint64_t SurfaceBaseAddress = 0;
    uint32_t Height = 0, Width = 0; // U14-1
    uint32_t LOD = 0;
    uint32_t Depth = 0; // U11-1
    uint32_t MinimumArrayElement = 0;
    uint32_t MOCS = 0;
    uint32_t TiledResourceMode = NONE; // SKL+
    uint32_t MipTailStartLOD = 0;      // SKL+
    uint32_t RenderTargetViewExtent = 0;
    uint32_t SurfaceQPitch = 0; // QPitch[16:2]

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x05, DWordLength);
        dw[1] = static_cast<uint32_t>(u(SurfaceType, 29, 31) | u(DepthWriteEnable, 28, 28) | u(StencilWriteEnable, 27, 27) |
                                      u(HierarchicalDepthBufferEnable, 22, 22) | u(SurfaceFormat, 18, 20) | u(SurfacePitch, 0, 17));
        if constexpr (G >= 110) dw[1] |= static_cast<uint32_t>(u(CornerTexelMode, 23, 23));
        put64(dw + 2, SurfaceBaseAddress);
        dw[4] = static_cast<uint32_t>(u(Height, 18, 31) | u(Width, 4, 17) | u(LOD, 0, 3));
        dw[5] = static_cast<uint32_t>(u(Depth, 21, 31) | u(MinimumArrayElement, 10, 20) | u(MOCS, 0, 6));
        dw[6] = G >= 90 ? static_cast<uint32_t>(u(TiledResourceMode, 30, 31) | u(MipTailStartLOD, 26, 29)) : 0;
        dw[7] = static_cast<uint32_t>(u(RenderTargetViewExtent, 21, 31) | u(SurfaceQPitch, 0, 14));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a 3DSTATE_HIER_DEPTH_BUFFER
template <uint32_t G> struct T3DSTATE_HIER_DEPTH_BUFFER {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 5, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t MOCS = 0;
    bool CornerTexelMode = false; // ICL
    uint32_t SurfacePitch = 0;    // U17-1 bytes
    uint64_t SurfaceBaseAddress = 0;
    uint32_t SurfaceQPitch = 0; // QPitch[16:2]

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x07, DWordLength);
        dw[1] = static_cast<uint32_t>(u(MOCS, 25, 31) | u(SurfacePitch, 0, 16));
        if constexpr (G >= 110) dw[1] |= static_cast<uint32_t>(u(CornerTexelMode, 22, 22));
        put64(dw + 2, SurfaceBaseAddress);
        dw[4] = static_cast<uint32_t>(u(SurfaceQPitch, 0, 14));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a 3DSTATE_STENCIL_BUFFER
template <uint32_t G> struct T3DSTATE_STENCIL_BUFFER {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 5, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    bool StencilBufferEnable = false;
    uint32_t MOCS = 0;
    bool CornerTexelMode = false; // ICL
    uint32_t SurfacePitch = 0;    // U17-1 bytes
    uint64_t SurfaceBaseAddress = 0;
    uint32_t SurfaceQPitch = 0; // QPitch[16:2]

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x06, DWordLength);
        dw[1] = static_cast<uint32_t>(u(StencilBufferEnable, 31, 31) | u(MOCS, 22, 28) | u(SurfacePitch, 0, 16));
        if constexpr (G >= 110) dw[1] |= static_cast<uint32_t>(u(CornerTexelMode, 21, 21));
        put64(dw + 2, SurfaceBaseAddress);
        dw[4] = static_cast<uint32_t>(u(SurfaceQPitch, 0, 14));
    }
};

// SKL vol 2d, BDW vol 2d VERTEX_BUFFER_STATE
template <uint32_t G> struct VERTEX_BUFFER_STATE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 4;
    uint32_t VertexBufferIndex = 0;
    uint32_t MOCS = 0;
    bool AddressModifyEnable = false;
    bool NullVertexBuffer = false;
    uint32_t BufferPitch = 0;
    uint64_t BufferStartingAddress = 0;
    uint32_t BufferSize = 0; // bytes

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = static_cast<uint32_t>(u(VertexBufferIndex, 26, 31) | u(MOCS, 16, 22) | u(AddressModifyEnable, 14, 14) |
                                      u(NullVertexBuffer, 13, 13) | u(BufferPitch, 0, 11));
        put64(dw + 1, BufferStartingAddress);
        dw[3] = BufferSize;
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a 3DSTATE_VERTEX_BUFFERS: header, VERTEX_BUFFER_STATE structures follow
template <uint32_t G> struct T3DSTATE_VERTEX_BUFFERS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 1, kBias = 2;
    uint32_t DWordLength = 3; // 4b - 1 for b buffers

    void pack(uint32_t* dw) const { dw[0] = pk::gfxpipe(3, 0, 0x08, DWordLength); }
};

// SKL vol 2d, BDW vol 2d VERTEX_ELEMENT_STATE
template <uint32_t G> struct VERTEX_ELEMENT_STATE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t VFCOMP_NOSTORE = 0, VFCOMP_STORE_SRC = 1, VFCOMP_STORE_0 = 2, VFCOMP_STORE_1_FP = 3,
                              VFCOMP_STORE_1_INT = 4, VFCOMP_STORE_PID = 7;
    uint32_t VertexBufferIndex = 0;
    bool Valid = false;
    uint32_t SourceElementFormat = 0; // SURFACE_FORMAT
    bool EdgeFlagEnable = false;
    uint32_t SourceElementOffset = 0;
    uint32_t Component0Control = VFCOMP_NOSTORE, Component1Control = VFCOMP_NOSTORE;
    uint32_t Component2Control = VFCOMP_NOSTORE, Component3Control = VFCOMP_NOSTORE;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = static_cast<uint32_t>(u(VertexBufferIndex, 26, 31) | u(Valid, 25, 25) | u(SourceElementFormat, 16, 24) |
                                      u(EdgeFlagEnable, 15, 15) | u(SourceElementOffset, 0, 11));
        dw[1] = static_cast<uint32_t>(u(Component0Control, 28, 30) | u(Component1Control, 24, 26) | u(Component2Control, 20, 22) |
                                      u(Component3Control, 16, 18));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a 3DSTATE_VERTEX_ELEMENTS: header, VERTEX_ELEMENT_STATE structures follow
template <uint32_t G> struct T3DSTATE_VERTEX_ELEMENTS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 1, kBias = 2;
    uint32_t DWordLength = 1; // 2e - 1 for e elements

    void pack(uint32_t* dw) const { dw[0] = pk::gfxpipe(3, 0, 0x09, DWordLength); }
};

} // namespace fb::gen8::gx
