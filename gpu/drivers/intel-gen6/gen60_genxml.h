// Intel Gen6 (Sandy Bridge) command and state packers (generated from Mesa genxml)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Source: Mesa src/intel/genxml (git ce19b2e1875bd70e1f2c335d3806ca71200609c2), gen60.xml (SNB, gen 6) with imports:
//   gen60.xml
//   gen50.xml
//   gen45.xml
//   gen40.xml
// Regenerate with gpu/drivers/intel-xe/gen/genxml.cc; do not edit.
//
// Copyright (C) 2016 Intel Corporation
//
// Permission is hereby granted, free of charge, to any person obtaining a
// copy of this software and associated documentation files (the "Software"),
// to deal in the Software without restriction, including without limitation
// the rights to use, copy, modify, merge, publish, distribute, sublicense,
// and/or sell copies of the Software, and to permit persons to whom the
// Software is furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice (including the next
// paragraph) shall be included in all copies or substantial portions of the
// Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
// THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
// FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
// IN THE SOFTWARE.

#pragma once

#include <stdint.h>

namespace fb::gen6::gx60 {

namespace detail {

constexpr uint64_t m(uint32_t w) { return w >= 64 ? ~uint64_t(0) : (uint64_t(1) << w) - 1; }
constexpr uint64_t u(uint64_t v, uint32_t s, uint32_t e) { return (v & m(e - s + 1)) << s; }
constexpr uint64_t i(int64_t v, uint32_t s, uint32_t e) { return (uint64_t(v) & m(e - s + 1)) << s; }
// address/offset: already positioned, only the field bits are kept
constexpr uint64_t a(uint64_t v, uint32_t s, uint32_t e) { return v & (m(e - s + 1) << s); }
inline uint64_t f(float v, uint32_t s) {
    uint32_t b;
    __builtin_memcpy(&b, &v, sizeof(b));
    return uint64_t(b) << s;
}
// v * 2^frac rounded to nearest, half away from zero (llroundf)
constexpr uint64_t uf(float v, uint32_t s, uint32_t e, uint32_t frac) {
    const float x = v * float(1u << frac);
    if (!(x > 0.0f)) return 0;
    uint32_t r = uint32_t(x);
    if (x - float(r) >= 0.5f) ++r;
    return u(r, s, e);
}
constexpr uint64_t sf(float v, uint32_t s, uint32_t e, uint32_t frac) {
    const float x = v * float(1u << frac);
    int32_t r = int32_t(x);
    const float d = x - float(r);
    if (d >= 0.5f) ++r;
    else if (d <= -0.5f) --r;
    return i(r, s, e);
}
// single dword struct packed into a sub-dword field
template <class S> inline uint64_t st(const S& v, uint32_t s, uint32_t e) {
    uint32_t t[1];
    v.pack(t);
    return u(t[0], s, e);
}
inline void put2(uint32_t* dw, uint64_t v) {
    dw[0] |= uint32_t(v);
    dw[1] |= uint32_t(v >> 32);
}

} // namespace detail

// enum 3D_Color_Buffer_Blend_Factor
inline constexpr uint32_t BLENDFACTOR_ONE = 1;
inline constexpr uint32_t BLENDFACTOR_SRC_COLOR = 2;
inline constexpr uint32_t BLENDFACTOR_SRC_ALPHA = 3;
inline constexpr uint32_t BLENDFACTOR_DST_ALPHA = 4;
inline constexpr uint32_t BLENDFACTOR_DST_COLOR = 5;
inline constexpr uint32_t BLENDFACTOR_SRC_ALPHA_SATURATE = 6;
inline constexpr uint32_t BLENDFACTOR_CONST_COLOR = 7;
inline constexpr uint32_t BLENDFACTOR_CONST_ALPHA = 8;
inline constexpr uint32_t BLENDFACTOR_SRC1_COLOR = 9;
inline constexpr uint32_t BLENDFACTOR_SRC1_ALPHA = 10;
inline constexpr uint32_t BLENDFACTOR_ZERO = 17;
inline constexpr uint32_t BLENDFACTOR_INV_SRC_COLOR = 18;
inline constexpr uint32_t BLENDFACTOR_INV_SRC_ALPHA = 19;
inline constexpr uint32_t BLENDFACTOR_INV_DST_ALPHA = 20;
inline constexpr uint32_t BLENDFACTOR_INV_DST_COLOR = 21;
inline constexpr uint32_t BLENDFACTOR_INV_CONST_COLOR = 23;
inline constexpr uint32_t BLENDFACTOR_INV_CONST_ALPHA = 24;
inline constexpr uint32_t BLENDFACTOR_INV_SRC1_COLOR = 25;
inline constexpr uint32_t BLENDFACTOR_INV_SRC1_ALPHA = 26;

// enum 3D_Color_Buffer_Blend_Function
inline constexpr uint32_t BLENDFUNCTION_ADD = 0;
inline constexpr uint32_t BLENDFUNCTION_SUBTRACT = 1;
inline constexpr uint32_t BLENDFUNCTION_REVERSE_SUBTRACT = 2;
inline constexpr uint32_t BLENDFUNCTION_MIN = 3;
inline constexpr uint32_t BLENDFUNCTION_MAX = 4;

// enum 3D_Compare_Function
inline constexpr uint32_t COMPAREFUNCTION_ALWAYS = 0;
inline constexpr uint32_t COMPAREFUNCTION_NEVER = 1;
inline constexpr uint32_t COMPAREFUNCTION_LESS = 2;
inline constexpr uint32_t COMPAREFUNCTION_EQUAL = 3;
inline constexpr uint32_t COMPAREFUNCTION_LEQUAL = 4;
inline constexpr uint32_t COMPAREFUNCTION_GREATER = 5;
inline constexpr uint32_t COMPAREFUNCTION_NOTEQUAL = 6;
inline constexpr uint32_t COMPAREFUNCTION_GEQUAL = 7;

// enum 3D_Logic_Op_Function
inline constexpr uint32_t LOGICOP_CLEAR = 0;
inline constexpr uint32_t LOGICOP_NOR = 1;
inline constexpr uint32_t LOGICOP_AND_INVERTED = 2;
inline constexpr uint32_t LOGICOP_COPY_INVERTED = 3;
inline constexpr uint32_t LOGICOP_AND_REVERSE = 4;
inline constexpr uint32_t LOGICOP_INVERT = 5;
inline constexpr uint32_t LOGICOP_XOR = 6;
inline constexpr uint32_t LOGICOP_NAND = 7;
inline constexpr uint32_t LOGICOP_AND = 8;
inline constexpr uint32_t LOGICOP_EQUIV = 9;
inline constexpr uint32_t LOGICOP_NOOP = 10;
inline constexpr uint32_t LOGICOP_OR_INVERTED = 11;
inline constexpr uint32_t LOGICOP_COPY = 12;
inline constexpr uint32_t LOGICOP_OR_REVERSE = 13;
inline constexpr uint32_t LOGICOP_OR = 14;
inline constexpr uint32_t LOGICOP_SET = 15;

// enum 3D_Prim_Topo_Type
inline constexpr uint32_t _3DPRIM_POINTLIST = 1;
inline constexpr uint32_t _3DPRIM_LINELIST = 2;
inline constexpr uint32_t _3DPRIM_LINESTRIP = 3;
inline constexpr uint32_t _3DPRIM_TRILIST = 4;
inline constexpr uint32_t _3DPRIM_TRISTRIP = 5;
inline constexpr uint32_t _3DPRIM_TRIFAN = 6;
inline constexpr uint32_t _3DPRIM_QUADLIST = 7;
inline constexpr uint32_t _3DPRIM_QUADSTRIP = 8;
inline constexpr uint32_t _3DPRIM_LINELIST_ADJ = 9;
inline constexpr uint32_t _3DPRIM_LINESTRIP_ADJ = 10;
inline constexpr uint32_t _3DPRIM_TRILIST_ADJ = 11;
inline constexpr uint32_t _3DPRIM_TRISTRIP_ADJ = 12;
inline constexpr uint32_t _3DPRIM_TRISTRIP_REVERSE = 13;
inline constexpr uint32_t _3DPRIM_POLYGON = 14;
inline constexpr uint32_t _3DPRIM_RECTLIST = 15;
inline constexpr uint32_t _3DPRIM_LINELOOP = 16;
inline constexpr uint32_t _3DPRIM_POINTLIST_BF = 17;
inline constexpr uint32_t _3DPRIM_LINESTRIP_CONT = 18;
inline constexpr uint32_t _3DPRIM_LINESTRIP_BF = 19;
inline constexpr uint32_t _3DPRIM_LINESTRIP_CONT_BF = 20;
inline constexpr uint32_t _3DPRIM_TRIFAN_NOSTIPPLE = 22;

// enum 3D_Stencil_Operation
inline constexpr uint32_t STENCILOP_KEEP = 0;
inline constexpr uint32_t STENCILOP_ZERO = 1;
inline constexpr uint32_t STENCILOP_REPLACE = 2;
inline constexpr uint32_t STENCILOP_INCRSAT = 3;
inline constexpr uint32_t STENCILOP_DECRSAT = 4;
inline constexpr uint32_t STENCILOP_INCR = 5;
inline constexpr uint32_t STENCILOP_DECR = 6;
inline constexpr uint32_t STENCILOP_INVERT = 7;

// enum 3D_Vertex_Component_Control
inline constexpr uint32_t VFCOMP_NOSTORE = 0;
inline constexpr uint32_t VFCOMP_STORE_SRC = 1;
inline constexpr uint32_t VFCOMP_STORE_0 = 2;
inline constexpr uint32_t VFCOMP_STORE_1_FP = 3;
inline constexpr uint32_t VFCOMP_STORE_1_INT = 4;
inline constexpr uint32_t VFCOMP_STORE_VID = 5;
inline constexpr uint32_t VFCOMP_STORE_IID = 6;
inline constexpr uint32_t VFCOMP_STORE_PID = 7;

// enum Texture Coordinate Mode
inline constexpr uint32_t TCM_WRAP = 0;
inline constexpr uint32_t TCM_MIRROR = 1;
inline constexpr uint32_t TCM_CLAMP = 2;
inline constexpr uint32_t TCM_CUBE = 3;
inline constexpr uint32_t TCM_CLAMP_BORDER = 4;
inline constexpr uint32_t TCM_MIRROR_ONCE = 5;

// instruction MI_NOOP (gen60.xml)
struct MI_NOOP {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kBias = 1;
    uint32_t IdentificationNumber = 0;
    bool IdentificationNumberRegisterWriteEnable = false;
    uint32_t MICommandOpcode = 0;
    uint32_t CommandType = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(IdentificationNumber, 0, 21));
        dw[0] |= uint32_t(detail::u(IdentificationNumberRegisterWriteEnable, 22, 22));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction MI_BATCH_BUFFER_START (gen60.xml)
struct MI_BATCH_BUFFER_START {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t ASI_GGTT = 0;
    static constexpr uint32_t ASI_PPGTT = 1;
    uint32_t DWordLength = 0;
    uint32_t AddressSpaceIndicator = 0;
    bool ClearCommandBufferEnable = false;
    uint32_t MICommandOpcode = 49;
    uint32_t CommandType = 0;
    uint64_t BatchBufferStartAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(AddressSpaceIndicator, 8, 8));
        dw[0] |= uint32_t(detail::u(ClearCommandBufferEnable, 11, 11));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(BatchBufferStartAddress, 2, 31));
    }
};

// instruction MI_BATCH_BUFFER_END (gen60.xml)
struct MI_BATCH_BUFFER_END {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kBias = 1;
    uint32_t MICommandOpcode = 10;
    uint32_t CommandType = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction MI_LOAD_REGISTER_IMM (gen60.xml)
struct MI_LOAD_REGISTER_IMM {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 1;
    uint32_t ByteWriteDisables = 0;
    uint32_t MICommandOpcode = 34;
    uint32_t CommandType = 0;
    uint64_t RegisterOffset = 0;
    uint32_t DataDWord = 0;
    // variable length: 64-bit elements from dword 3 bit 0, appended by the caller:
    //   Register Offset (bits 2..22, offset)
    //   Data DWord (bits 32..63, uint)
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(ByteWriteDisables, 8, 11));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(RegisterOffset, 2, 22));
        dw[2] |= uint32_t(detail::u(DataDWord, 0, 31));
    }
};

// instruction MI_STORE_DATA_IMM (gen60.xml)
struct MI_STORE_DATA_IMM {
    static constexpr uint32_t kLength = 4;
    // fields extend beyond kLength: pack(dw, n) writes n (kLength..kMaxLength) dwords, the
    // parts beyond n are dropped; set DWordLength = n - kBias
    static constexpr uint32_t kMaxLength = 5;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 2;
    bool UseGlobalGTT = false;
    uint32_t MICommandOpcode = 32;
    uint32_t CommandType = 0;
    uint32_t CoreModeEnable = 0;
    uint64_t Address = 0;
    uint64_t ImmediateData = 0;
    void pack(uint32_t* dw, uint32_t n = kLength) const {
        for (uint32_t i = 0; i < n; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 5));
        dw[0] |= uint32_t(detail::u(UseGlobalGTT, 22, 22));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[2] |= uint32_t(detail::u(CoreModeEnable, 0, 0));
        dw[2] |= uint32_t(detail::a(Address, 2, 31));
        {
            const uint64_t v = detail::u(ImmediateData, 0, 63);
            dw[3] |= uint32_t(v);
            if (n > 4) dw[4] |= uint32_t(v >> 32);
        }
    }
};

// instruction MI_STORE_REGISTER_MEM (gen60.xml)
struct MI_STORE_REGISTER_MEM {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 1;
    bool UseGlobalGTT = false;
    uint32_t MICommandOpcode = 36;
    uint32_t CommandType = 0;
    uint64_t RegisterAddress = 0;
    uint64_t MemoryAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(UseGlobalGTT, 22, 22));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(RegisterAddress, 2, 22));
        dw[2] |= uint32_t(detail::a(MemoryAddress, 2, 31));
    }
};

// instruction MI_FLUSH_DW (gen60.xml)
struct MI_FLUSH_DW {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t DAT_PPGTT = 0;
    static constexpr uint32_t DAT_GGTT = 1;
    uint32_t DWordLength = 2;
    bool VideoPipelineCacheInvalidate = false;
    bool NotifyEnable = false;
    uint32_t PostSyncOperation = 0;
    bool SynchronizeGFDTSurface = false;
    bool TLBInvalidate = false;
    bool StoreDataIndex = false;
    uint32_t MICommandOpcode = 38;
    uint32_t CommandType = 0;
    uint32_t DestinationAddressType = 0;
    uint64_t Address = 0;
    uint32_t ImmediateData[2]{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 5));
        dw[0] |= uint32_t(detail::u(VideoPipelineCacheInvalidate, 7, 7));
        dw[0] |= uint32_t(detail::u(NotifyEnable, 8, 8));
        dw[0] |= uint32_t(detail::u(PostSyncOperation, 14, 15));
        dw[0] |= uint32_t(detail::u(SynchronizeGFDTSurface, 17, 17));
        dw[0] |= uint32_t(detail::u(TLBInvalidate, 18, 18));
        dw[0] |= uint32_t(detail::u(StoreDataIndex, 21, 21));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(DestinationAddressType, 2, 2));
        dw[1] |= uint32_t(detail::a(Address, 3, 31));
        dw[2] |= uint32_t(detail::u(ImmediateData[0], 0, 31));
        dw[3] |= uint32_t(detail::u(ImmediateData[1], 0, 31));
    }
};

// instruction PIPE_CONTROL (gen60.xml)
struct PIPE_CONTROL {
    static constexpr uint32_t kLength = 5;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t NoWrite = 0;
    static constexpr uint32_t WriteImmediateData = 1;
    static constexpr uint32_t WritePSDepthCount = 2;
    static constexpr uint32_t WriteTimestamp = 3;
    static constexpr uint32_t DAT_GGTT = 1;
    uint32_t DWordLength = 3;
    uint32_t _3DCommandSubOpcode = 0;
    uint32_t _3DCommandOpcode = 2;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    bool DepthCacheFlushEnable = false;
    bool StallAtPixelScoreboard = false;
    bool StateCacheInvalidationEnable = false;
    bool ConstantCacheInvalidationEnable = false;
    bool VFCacheInvalidationEnable = false;
    bool NotifyEnable = false;
    bool IndirectStatePointersDisable = false;
    bool TextureCacheInvalidationEnable = false;
    bool InstructionCacheInvalidateEnable = false;
    bool RenderTargetCacheFlushEnable = false;
    bool DepthStallEnable = false;
    uint32_t PostSyncOperation = 0;
    bool GenericMediaStateClear = false;
    bool SynchronizeGFDTSurface = false;
    bool TLBInvalidate = false;
    bool GlobalSnapshotCountReset = false;
    bool CommandStreamerStallEnable = false;
    uint32_t StoreDataIndex = 0;
    uint32_t DestinationAddressType = 0;
    uint64_t Address = 0;
    uint64_t ImmediateData = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(DepthCacheFlushEnable, 0, 0));
        dw[1] |= uint32_t(detail::u(StallAtPixelScoreboard, 1, 1));
        dw[1] |= uint32_t(detail::u(StateCacheInvalidationEnable, 2, 2));
        dw[1] |= uint32_t(detail::u(ConstantCacheInvalidationEnable, 3, 3));
        dw[1] |= uint32_t(detail::u(VFCacheInvalidationEnable, 4, 4));
        dw[1] |= uint32_t(detail::u(NotifyEnable, 8, 8));
        dw[1] |= uint32_t(detail::u(IndirectStatePointersDisable, 9, 9));
        dw[1] |= uint32_t(detail::u(TextureCacheInvalidationEnable, 10, 10));
        dw[1] |= uint32_t(detail::u(InstructionCacheInvalidateEnable, 11, 11));
        dw[1] |= uint32_t(detail::u(RenderTargetCacheFlushEnable, 12, 12));
        dw[1] |= uint32_t(detail::u(DepthStallEnable, 13, 13));
        dw[1] |= uint32_t(detail::u(PostSyncOperation, 14, 15));
        dw[1] |= uint32_t(detail::u(GenericMediaStateClear, 16, 16));
        dw[1] |= uint32_t(detail::u(SynchronizeGFDTSurface, 17, 17));
        dw[1] |= uint32_t(detail::u(TLBInvalidate, 18, 18));
        dw[1] |= uint32_t(detail::u(GlobalSnapshotCountReset, 19, 19));
        dw[1] |= uint32_t(detail::u(CommandStreamerStallEnable, 20, 20));
        dw[1] |= uint32_t(detail::u(StoreDataIndex, 21, 21));
        dw[2] |= uint32_t(detail::u(DestinationAddressType, 2, 2));
        dw[2] |= uint32_t(detail::a(Address, 3, 31));
        detail::put2(dw + 3, detail::u(ImmediateData, 0, 63));
    }
};

// instruction PIPELINE_SELECT (gen60.xml)
struct PIPELINE_SELECT {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kBias = 1;
    static constexpr uint32_t _3D = 0;
    static constexpr uint32_t Media = 1;
    uint32_t PipelineSelection = 0;
    uint32_t _3DCommandSubOpcode = 4;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 1;
    uint32_t CommandType = 3;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(PipelineSelection, 0, 1));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction STATE_BASE_ADDRESS (gen60.xml)
struct STATE_BASE_ADDRESS {
    static constexpr uint32_t kLength = 10;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 8;
    uint32_t _3DCommandSubOpcode = 1;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 0;
    uint32_t CommandType = 3;
    bool GeneralStateBaseAddressModifyEnable = false;
    uint32_t StatelessDataPortAccessForceWriteThru = 0;
    uint32_t StatelessDataPortAccessMOCS = 0;
    uint32_t GeneralStateMOCS = 0;
    uint64_t GeneralStateBaseAddress = 0;
    bool SurfaceStateBaseAddressModifyEnable = false;
    uint32_t SurfaceStateMOCS = 0;
    uint64_t SurfaceStateBaseAddress = 0;
    bool DynamicStateBaseAddressModifyEnable = false;
    uint32_t DynamicStateMOCS = 0;
    uint64_t DynamicStateBaseAddress = 0;
    bool IndirectObjectBaseAddressModifyEnable = false;
    uint32_t IndirectObjectMOCS = 0;
    uint64_t IndirectObjectBaseAddress = 0;
    bool InstructionBaseAddressModifyEnable = false;
    uint32_t InstructionMOCS = 0;
    uint64_t InstructionBaseAddress = 0;
    bool GeneralStateAccessUpperBoundModifyEnable = false;
    uint64_t GeneralStateAccessUpperBound = 0;
    bool DynamicStateAccessUpperBoundModifyEnable = false;
    uint64_t DynamicStateAccessUpperBound = 0;
    bool IndirectObjectAccessUpperBoundModifyEnable = false;
    uint64_t IndirectObjectAccessUpperBound = 0;
    bool InstructionAccessUpperBoundModifyEnable = false;
    uint64_t InstructionAccessUpperBound = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(GeneralStateBaseAddressModifyEnable, 0, 0));
        dw[1] |= uint32_t(detail::u(StatelessDataPortAccessForceWriteThru, 3, 3));
        dw[1] |= uint32_t(detail::u(StatelessDataPortAccessMOCS, 4, 7));
        dw[1] |= uint32_t(detail::u(GeneralStateMOCS, 8, 11));
        dw[1] |= uint32_t(detail::a(GeneralStateBaseAddress, 12, 31));
        dw[2] |= uint32_t(detail::u(SurfaceStateBaseAddressModifyEnable, 0, 0));
        dw[2] |= uint32_t(detail::u(SurfaceStateMOCS, 8, 11));
        dw[2] |= uint32_t(detail::a(SurfaceStateBaseAddress, 12, 31));
        dw[3] |= uint32_t(detail::u(DynamicStateBaseAddressModifyEnable, 0, 0));
        dw[3] |= uint32_t(detail::u(DynamicStateMOCS, 8, 11));
        dw[3] |= uint32_t(detail::a(DynamicStateBaseAddress, 12, 31));
        dw[4] |= uint32_t(detail::u(IndirectObjectBaseAddressModifyEnable, 0, 0));
        dw[4] |= uint32_t(detail::u(IndirectObjectMOCS, 8, 11));
        dw[4] |= uint32_t(detail::a(IndirectObjectBaseAddress, 12, 31));
        dw[5] |= uint32_t(detail::u(InstructionBaseAddressModifyEnable, 0, 0));
        dw[5] |= uint32_t(detail::u(InstructionMOCS, 8, 11));
        dw[5] |= uint32_t(detail::a(InstructionBaseAddress, 12, 31));
        dw[6] |= uint32_t(detail::u(GeneralStateAccessUpperBoundModifyEnable, 0, 0));
        dw[6] |= uint32_t(detail::a(GeneralStateAccessUpperBound, 12, 31));
        dw[7] |= uint32_t(detail::u(DynamicStateAccessUpperBoundModifyEnable, 0, 0));
        dw[7] |= uint32_t(detail::a(DynamicStateAccessUpperBound, 12, 31));
        dw[8] |= uint32_t(detail::u(IndirectObjectAccessUpperBoundModifyEnable, 0, 0));
        dw[8] |= uint32_t(detail::a(IndirectObjectAccessUpperBound, 12, 31));
        dw[9] |= uint32_t(detail::u(InstructionAccessUpperBoundModifyEnable, 0, 0));
        dw[9] |= uint32_t(detail::a(InstructionAccessUpperBound, 12, 31));
    }
};

// instruction STATE_SIP (gen40.xml)
struct STATE_SIP {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 2;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 0;
    uint32_t CommandType = 3;
    uint64_t SystemInstructionPointer = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(SystemInstructionPointer, 4, 31));
    }
};

// instruction 3DSTATE_VF_STATISTICS (gen45.xml)
struct T3DSTATE_VF_STATISTICS {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kBias = 1;
    bool StatisticsEnable = false;
    uint32_t _3DCommandSubOpcode = 11;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 1;
    uint32_t CommandType = 3;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(StatisticsEnable, 0, 0));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// struct VERTEX_BUFFER_STATE (gen60.xml)
struct VERTEX_BUFFER_STATE {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t VERTEXDATA = 0;
    static constexpr uint32_t INSTANCEDATA = 1;
    uint32_t BufferPitch = 0;
    bool VertexFetchInvalidate = false;
    bool NullVertexBuffer = false;
    uint32_t MOCS = 0;
    uint32_t BufferAccessType = 0;
    uint32_t VertexBufferIndex = 0;
    uint64_t BufferStartingAddress = 0;
    uint64_t EndAddress = 0;
    uint32_t InstanceDataStepRate = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(BufferPitch, 0, 11));
        dw[0] |= uint32_t(detail::u(VertexFetchInvalidate, 12, 12));
        dw[0] |= uint32_t(detail::u(NullVertexBuffer, 13, 13));
        dw[0] |= uint32_t(detail::u(MOCS, 16, 19));
        dw[0] |= uint32_t(detail::u(BufferAccessType, 20, 20));
        dw[0] |= uint32_t(detail::u(VertexBufferIndex, 26, 31));
        dw[1] |= uint32_t(detail::a(BufferStartingAddress, 0, 31));
        dw[2] |= uint32_t(detail::a(EndAddress, 0, 31));
        dw[3] |= uint32_t(detail::u(InstanceDataStepRate, 0, 31));
    }
};

// instruction 3DSTATE_VERTEX_BUFFERS (gen40.xml)
struct T3DSTATE_VERTEX_BUFFERS {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 3;
    uint32_t _3DCommandSubOpcode = 8;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    // variable length: 128-bit elements from dword 1 bit 0, appended by the caller:
    //   Vertex Buffer State (bits 0..127, VERTEX_BUFFER_STATE)
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// struct VERTEX_ELEMENT_STATE (gen60.xml)
struct VERTEX_ELEMENT_STATE {
    static constexpr uint32_t kLength = 2;
    uint32_t SourceElementOffset = 0;
    bool EdgeFlagEnable = false;
    uint32_t SourceElementFormat = 0;
    bool Valid = false;
    uint32_t VertexBufferIndex = 0;
    uint32_t Component3Control = 0;
    uint32_t Component2Control = 0;
    uint32_t Component1Control = 0;
    uint32_t Component0Control = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(SourceElementOffset, 0, 11));
        dw[0] |= uint32_t(detail::u(EdgeFlagEnable, 15, 15));
        dw[0] |= uint32_t(detail::u(SourceElementFormat, 16, 24));
        dw[0] |= uint32_t(detail::u(Valid, 25, 25));
        dw[0] |= uint32_t(detail::u(VertexBufferIndex, 26, 31));
        dw[1] |= uint32_t(detail::u(Component3Control, 16, 18));
        dw[1] |= uint32_t(detail::u(Component2Control, 20, 22));
        dw[1] |= uint32_t(detail::u(Component1Control, 24, 26));
        dw[1] |= uint32_t(detail::u(Component0Control, 28, 30));
    }
};

// instruction 3DSTATE_VERTEX_ELEMENTS (gen40.xml)
struct T3DSTATE_VERTEX_ELEMENTS {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 1;
    uint32_t _3DCommandSubOpcode = 9;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    // variable length: 64-bit elements from dword 1 bit 0, appended by the caller:
    //   Element (bits 0..63, VERTEX_ELEMENT_STATE)
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction 3DSTATE_INDEX_BUFFER (gen60.xml)
struct T3DSTATE_INDEX_BUFFER {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t INDEX_BYTE = 0;
    static constexpr uint32_t INDEX_WORD = 1;
    static constexpr uint32_t INDEX_DWORD = 2;
    uint32_t DWordLength = 1;
    uint32_t IndexFormat = 0;
    bool CutIndexEnable = false;
    uint32_t MOCS = 0;
    uint32_t _3DCommandSubOpcode = 10;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t BufferStartingAddress = 0;
    uint64_t BufferEndingAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(IndexFormat, 8, 9));
        dw[0] |= uint32_t(detail::u(CutIndexEnable, 10, 10));
        dw[0] |= uint32_t(detail::u(MOCS, 12, 15));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(BufferStartingAddress, 0, 31));
        dw[2] |= uint32_t(detail::a(BufferEndingAddress, 0, 31));
    }
};

// instruction 3DSTATE_VS (gen60.xml)
struct T3DSTATE_VS {
    static constexpr uint32_t kLength = 6;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t IEEE754 = 0;
    static constexpr uint32_t Alternate = 1;
    static constexpr uint32_t NoSamplers = 0;
    static constexpr uint32_t _14Samplers = 1;
    static constexpr uint32_t _58Samplers = 2;
    static constexpr uint32_t _912Samplers = 3;
    static constexpr uint32_t _1316Samplers = 4;
    uint32_t DWordLength = 4;
    uint32_t _3DCommandSubOpcode = 16;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t KernelStartPointer = 0;
    bool SoftwareExceptionEnable = false;
    bool IllegalOpcodeExceptionEnable = false;
    uint32_t FloatingPointMode = 0;
    uint32_t BindingTableEntryCount = 0;
    uint32_t SamplerCount = 0;
    bool VectorMaskEnable = false;
    bool SingleVertexDispatch = false;
    uint32_t PerThreadScratchSpace = 0;
    uint64_t ScratchSpaceBasePointer = 0;
    uint32_t VertexURBEntryReadOffset = 0;
    uint32_t VertexURBEntryReadLength = 0;
    uint32_t DispatchGRFStartRegisterForURBData = 0;
    bool Enable = false;
    bool VertexCacheDisable = false;
    bool StatisticsEnable = false;
    uint32_t MaximumNumberofThreads = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(KernelStartPointer, 6, 31));
        dw[2] |= uint32_t(detail::u(SoftwareExceptionEnable, 7, 7));
        dw[2] |= uint32_t(detail::u(IllegalOpcodeExceptionEnable, 13, 13));
        dw[2] |= uint32_t(detail::u(FloatingPointMode, 16, 16));
        dw[2] |= uint32_t(detail::u(BindingTableEntryCount, 18, 25));
        dw[2] |= uint32_t(detail::u(SamplerCount, 27, 29));
        dw[2] |= uint32_t(detail::u(VectorMaskEnable, 30, 30));
        dw[2] |= uint32_t(detail::u(SingleVertexDispatch, 31, 31));
        dw[3] |= uint32_t(detail::u(PerThreadScratchSpace, 0, 3));
        dw[3] |= uint32_t(detail::a(ScratchSpaceBasePointer, 10, 31));
        dw[4] |= uint32_t(detail::u(VertexURBEntryReadOffset, 4, 9));
        dw[4] |= uint32_t(detail::u(VertexURBEntryReadLength, 11, 16));
        dw[4] |= uint32_t(detail::u(DispatchGRFStartRegisterForURBData, 20, 24));
        dw[5] |= uint32_t(detail::u(Enable, 0, 0));
        dw[5] |= uint32_t(detail::u(VertexCacheDisable, 1, 1));
        dw[5] |= uint32_t(detail::u(StatisticsEnable, 10, 10));
        dw[5] |= uint32_t(detail::u(MaximumNumberofThreads, 25, 31));
    }
};

// instruction 3DSTATE_GS (gen60.xml)
struct T3DSTATE_GS {
    static constexpr uint32_t kLength = 7;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t IEEE754 = 0;
    static constexpr uint32_t Alternate = 1;
    static constexpr uint32_t NormalPriority = 0;
    static constexpr uint32_t HighPriority = 1;
    static constexpr uint32_t NoSamplers = 0;
    static constexpr uint32_t _14Samplers = 1;
    static constexpr uint32_t _58Samplers = 2;
    static constexpr uint32_t _912Samplers = 3;
    static constexpr uint32_t _1316Samplers = 4;
    static constexpr uint32_t LEADING = 0;
    static constexpr uint32_t TRAILING = 1;
    uint32_t DWordLength = 5;
    uint32_t _3DCommandSubOpcode = 17;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t KernelStartPointer = 0;
    bool SoftwareExceptionEnable = false;
    bool MaskStackExceptionEnable = false;
    bool IllegalOpcodeExceptionEnable = false;
    uint32_t FloatingPointMode = 0;
    uint32_t ThreadPriority = 0;
    uint32_t BindingTableEntryCount = 0;
    uint32_t SamplerCount = 0;
    bool VectorMaskEnable = false;
    bool SingleProgramFlow = false;
    uint32_t PerThreadScratchSpace = 0;
    uint64_t ScratchSpaceBasePointer = 0;
    uint32_t DispatchGRFStartRegisterForURBData = 0;
    uint32_t VertexURBEntryReadOffset = 0;
    uint32_t VertexURBEntryReadLength = 0;
    uint32_t RenderingEnabled = 0;
    bool SOStatisticsEnable = false;
    bool StatisticsEnable = false;
    uint32_t MaximumNumberofThreads = 0;
    bool Enable = false;
    uint32_t SVBIPostIncrementValue = 0;
    bool SVBIPostIncrementEnable = false;
    bool SVBIPayloadEnable = false;
    bool DiscardAdjacency = false;
    uint32_t ReorderMode = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(KernelStartPointer, 6, 31));
        dw[2] |= uint32_t(detail::u(SoftwareExceptionEnable, 7, 7));
        dw[2] |= uint32_t(detail::u(MaskStackExceptionEnable, 11, 11));
        dw[2] |= uint32_t(detail::u(IllegalOpcodeExceptionEnable, 13, 13));
        dw[2] |= uint32_t(detail::u(FloatingPointMode, 16, 16));
        dw[2] |= uint32_t(detail::u(ThreadPriority, 17, 17));
        dw[2] |= uint32_t(detail::u(BindingTableEntryCount, 18, 25));
        dw[2] |= uint32_t(detail::u(SamplerCount, 27, 29));
        dw[2] |= uint32_t(detail::u(VectorMaskEnable, 30, 30));
        dw[2] |= uint32_t(detail::u(SingleProgramFlow, 31, 31));
        dw[3] |= uint32_t(detail::u(PerThreadScratchSpace, 0, 3));
        dw[3] |= uint32_t(detail::a(ScratchSpaceBasePointer, 10, 31));
        dw[4] |= uint32_t(detail::u(DispatchGRFStartRegisterForURBData, 0, 3));
        dw[4] |= uint32_t(detail::u(VertexURBEntryReadOffset, 4, 9));
        dw[4] |= uint32_t(detail::u(VertexURBEntryReadLength, 11, 16));
        dw[5] |= uint32_t(detail::u(RenderingEnabled, 8, 8));
        dw[5] |= uint32_t(detail::u(SOStatisticsEnable, 9, 9));
        dw[5] |= uint32_t(detail::u(StatisticsEnable, 10, 10));
        dw[5] |= uint32_t(detail::u(MaximumNumberofThreads, 25, 31));
        dw[6] |= uint32_t(detail::u(Enable, 15, 15));
        dw[6] |= uint32_t(detail::u(SVBIPostIncrementValue, 16, 25));
        dw[6] |= uint32_t(detail::u(SVBIPostIncrementEnable, 27, 27));
        dw[6] |= uint32_t(detail::u(SVBIPayloadEnable, 28, 28));
        dw[6] |= uint32_t(detail::u(DiscardAdjacency, 29, 29));
        dw[6] |= uint32_t(detail::u(ReorderMode, 30, 30));
    }
};

// instruction 3DSTATE_CLIP (gen60.xml)
struct T3DSTATE_CLIP {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t Vertex0 = 0;
    static constexpr uint32_t Vertex1 = 1;
    static constexpr uint32_t Vertex2 = 2;
    static constexpr uint32_t CLIPMODE_NORMAL = 0;
    static constexpr uint32_t CLIPMODE_REJECT_ALL = 3;
    static constexpr uint32_t CLIPMODE_ACCEPT_ALL = 4;
    static constexpr uint32_t APIMODE_OGL = 0;
    static constexpr uint32_t APIMODE_D3D = 1;
    uint32_t DWordLength = 2;
    uint32_t _3DCommandSubOpcode = 18;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t UserClipDistanceCullTestEnableBitmask = 0;
    bool StatisticsEnable = false;
    uint32_t TriangleFanProvokingVertexSelect = 0;
    uint32_t LineStripListProvokingVertexSelect = 0;
    uint32_t TriangleStripListProvokingVertexSelect = 0;
    bool NonPerspectiveBarycentricEnable = false;
    bool PerspectiveDivideDisable = false;
    uint32_t ClipMode = 0;
    uint32_t UserClipDistanceClipTestEnableBitmask = 0;
    bool GuardbandClipTestEnable = false;
    bool ViewportZClipTestEnable = false;
    bool ViewportXYClipTestEnable = false;
    uint32_t APIMode = 0;
    bool ClipEnable = false;
    uint32_t MaximumVPIndex = 0;
    bool ForceZeroRTAIndexEnable = false;
    float MaximumPointWidth = 0.0f;
    float MinimumPointWidth = 0.0f;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(UserClipDistanceCullTestEnableBitmask, 0, 7));
        dw[1] |= uint32_t(detail::u(StatisticsEnable, 10, 10));
        dw[2] |= uint32_t(detail::u(TriangleFanProvokingVertexSelect, 0, 1));
        dw[2] |= uint32_t(detail::u(LineStripListProvokingVertexSelect, 2, 3));
        dw[2] |= uint32_t(detail::u(TriangleStripListProvokingVertexSelect, 4, 5));
        dw[2] |= uint32_t(detail::u(NonPerspectiveBarycentricEnable, 8, 8));
        dw[2] |= uint32_t(detail::u(PerspectiveDivideDisable, 9, 9));
        dw[2] |= uint32_t(detail::u(ClipMode, 13, 15));
        dw[2] |= uint32_t(detail::u(UserClipDistanceClipTestEnableBitmask, 16, 23));
        dw[2] |= uint32_t(detail::u(GuardbandClipTestEnable, 26, 26));
        dw[2] |= uint32_t(detail::u(ViewportZClipTestEnable, 27, 27));
        dw[2] |= uint32_t(detail::u(ViewportXYClipTestEnable, 28, 28));
        dw[2] |= uint32_t(detail::u(APIMode, 30, 30));
        dw[2] |= uint32_t(detail::u(ClipEnable, 31, 31));
        dw[3] |= uint32_t(detail::u(MaximumVPIndex, 0, 3));
        dw[3] |= uint32_t(detail::u(ForceZeroRTAIndexEnable, 5, 5));
        dw[3] |= uint32_t(detail::uf(MaximumPointWidth, 6, 16, 3));
        dw[3] |= uint32_t(detail::uf(MinimumPointWidth, 17, 27, 3));
    }
};

// struct SF_OUTPUT_ATTRIBUTE_DETAIL (gen60.xml)
struct SF_OUTPUT_ATTRIBUTE_DETAIL {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t INPUTATTR = 0;
    static constexpr uint32_t INPUTATTR_FACING = 1;
    static constexpr uint32_t INPUTATTR_W = 2;
    static constexpr uint32_t INPUTATTR_FACING_W = 3;
    static constexpr uint32_t CONST_0000 = 0;
    static constexpr uint32_t CONST_0001_FLOAT = 1;
    static constexpr uint32_t CONST_1111_FLOAT = 2;
    static constexpr uint32_t PRIM_ID = 3;
    uint32_t SourceAttribute = 0;
    uint32_t SwizzleSelect = 0;
    uint32_t ConstantSource = 0;
    uint32_t SwizzleControlMode = 0;
    bool ComponentOverrideX = false;
    bool ComponentOverrideY = false;
    bool ComponentOverrideZ = false;
    bool ComponentOverrideW = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(SourceAttribute, 0, 4));
        dw[0] |= uint32_t(detail::u(SwizzleSelect, 6, 7));
        dw[0] |= uint32_t(detail::u(ConstantSource, 9, 10));
        dw[0] |= uint32_t(detail::u(SwizzleControlMode, 11, 11));
        dw[0] |= uint32_t(detail::u(ComponentOverrideX, 12, 12));
        dw[0] |= uint32_t(detail::u(ComponentOverrideY, 13, 13));
        dw[0] |= uint32_t(detail::u(ComponentOverrideZ, 14, 14));
        dw[0] |= uint32_t(detail::u(ComponentOverrideW, 15, 15));
    }
};

// instruction 3DSTATE_SF (gen60.xml)
struct T3DSTATE_SF {
    static constexpr uint32_t kLength = 20;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t UPPERLEFT = 0;
    static constexpr uint32_t LOWERLEFT = 1;
    static constexpr uint32_t FRONTWINDING_CW = 0;
    static constexpr uint32_t FRONTWINDING_CCW = 1;
    static constexpr uint32_t FILL_MODE_SOLID = 0;
    static constexpr uint32_t FILL_MODE_WIREFRAME = 1;
    static constexpr uint32_t FILL_MODE_POINT = 2;
    static constexpr uint32_t MSRASTMODE_OFF_PIXEL = 0;
    static constexpr uint32_t MSRASTMODE_OFF_PATTERN = 1;
    static constexpr uint32_t MSRASTMODE_ON_PIXEL = 2;
    static constexpr uint32_t MSRASTMODE_ON_PATTERN = 3;
    static constexpr uint32_t _05pixels = 0;
    static constexpr uint32_t _10pixels = 1;
    static constexpr uint32_t _20pixels = 2;
    static constexpr uint32_t _40pixels = 3;
    static constexpr uint32_t CULLMODE_BOTH = 0;
    static constexpr uint32_t CULLMODE_NONE = 1;
    static constexpr uint32_t CULLMODE_FRONT = 2;
    static constexpr uint32_t CULLMODE_BACK = 3;
    static constexpr uint32_t Vertex = 0;
    static constexpr uint32_t State = 1;
    static constexpr uint32_t _8SubPixelPrecisionBits = 0;
    static constexpr uint32_t _4SubPixelPrecisionBits = 1;
    static constexpr uint32_t AALINEDISTANCE_TRUE = 1;
    static constexpr uint32_t Vertex0 = 0;
    static constexpr uint32_t Vertex1 = 1;
    static constexpr uint32_t Vertex2 = 2;
    uint32_t DWordLength = 18;
    uint32_t _3DCommandSubOpcode = 19;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t VertexURBEntryReadOffset = 0;
    uint32_t VertexURBEntryReadLength = 0;
    uint32_t PointSpriteTextureCoordinateOrigin = 0;
    bool AttributeSwizzleEnable = false;
    uint32_t NumberofSFOutputAttributes = 0;
    uint32_t FrontWinding = 0;
    bool ViewportTransformEnable = false;
    uint32_t BackFaceFillMode = 0;
    uint32_t FrontFaceFillMode = 0;
    bool GlobalDepthOffsetEnablePoint = false;
    bool GlobalDepthOffsetEnableWireframe = false;
    bool GlobalDepthOffsetEnableSolid = false;
    bool StatisticsEnable = false;
    bool LegacyGlobalDepthBiasEnable = false;
    uint32_t MultisampleRasterizationMode = 0;
    bool ScissorRectangleEnable = false;
    uint32_t LineEndCapAntialiasingRegionWidth = 0;
    float LineWidth = 0.0f;
    uint32_t CullMode = 0;
    bool AntialiasingEnable = false;
    float PointWidth = 0.0f;
    uint32_t PointWidthSource = 0;
    uint32_t VertexSubPixelPrecisionSelect = 0;
    uint32_t AALineDistanceMode = 0;
    uint32_t TriangleFanProvokingVertexSelect = 0;
    uint32_t LineStripListProvokingVertexSelect = 0;
    uint32_t TriangleStripListProvokingVertexSelect = 0;
    bool LastPixelEnable = false;
    float GlobalDepthOffsetConstant = 0.0f;
    float GlobalDepthOffsetScale = 0.0f;
    float GlobalDepthOffsetClamp = 0.0f;
    SF_OUTPUT_ATTRIBUTE_DETAIL Attribute[16]{};
    uint32_t PointSpriteTextureCoordinateEnable = 0;
    uint32_t ConstantInterpolationEnable = 0;
    uint32_t Attribute0WrapShortestEnables = 0;
    uint32_t Attribute1WrapShortestEnables = 0;
    uint32_t Attribute2WrapShortestEnables = 0;
    uint32_t Attribute3WrapShortestEnables = 0;
    uint32_t Attribute4WrapShortestEnables = 0;
    uint32_t Attribute5WrapShortestEnables = 0;
    uint32_t Attribute6WrapShortestEnables = 0;
    uint32_t Attribute7WrapShortestEnables = 0;
    uint32_t Attribute8WrapShortestEnables = 0;
    uint32_t Attribute9WrapShortestEnables = 0;
    uint32_t Attribute10WrapShortestEnables = 0;
    uint32_t Attribute11WrapShortestEnables = 0;
    uint32_t Attribute12WrapShortestEnables = 0;
    uint32_t Attribute13WrapShortestEnables = 0;
    uint32_t Attribute14WrapShortestEnables = 0;
    uint32_t Attribute15WrapShortestEnables = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(VertexURBEntryReadOffset, 4, 9));
        dw[1] |= uint32_t(detail::u(VertexURBEntryReadLength, 11, 15));
        dw[1] |= uint32_t(detail::u(PointSpriteTextureCoordinateOrigin, 20, 20));
        dw[1] |= uint32_t(detail::u(AttributeSwizzleEnable, 21, 21));
        dw[1] |= uint32_t(detail::u(NumberofSFOutputAttributes, 22, 27));
        dw[2] |= uint32_t(detail::u(FrontWinding, 0, 0));
        dw[2] |= uint32_t(detail::u(ViewportTransformEnable, 1, 1));
        dw[2] |= uint32_t(detail::u(BackFaceFillMode, 3, 4));
        dw[2] |= uint32_t(detail::u(FrontFaceFillMode, 5, 6));
        dw[2] |= uint32_t(detail::u(GlobalDepthOffsetEnablePoint, 7, 7));
        dw[2] |= uint32_t(detail::u(GlobalDepthOffsetEnableWireframe, 8, 8));
        dw[2] |= uint32_t(detail::u(GlobalDepthOffsetEnableSolid, 9, 9));
        dw[2] |= uint32_t(detail::u(StatisticsEnable, 10, 10));
        dw[2] |= uint32_t(detail::u(LegacyGlobalDepthBiasEnable, 11, 11));
        dw[3] |= uint32_t(detail::u(MultisampleRasterizationMode, 8, 9));
        dw[3] |= uint32_t(detail::u(ScissorRectangleEnable, 11, 11));
        dw[3] |= uint32_t(detail::u(LineEndCapAntialiasingRegionWidth, 16, 17));
        dw[3] |= uint32_t(detail::uf(LineWidth, 18, 27, 7));
        dw[3] |= uint32_t(detail::u(CullMode, 29, 30));
        dw[3] |= uint32_t(detail::u(AntialiasingEnable, 31, 31));
        dw[4] |= uint32_t(detail::uf(PointWidth, 0, 10, 3));
        dw[4] |= uint32_t(detail::u(PointWidthSource, 11, 11));
        dw[4] |= uint32_t(detail::u(VertexSubPixelPrecisionSelect, 12, 12));
        dw[4] |= uint32_t(detail::u(AALineDistanceMode, 14, 14));
        dw[4] |= uint32_t(detail::u(TriangleFanProvokingVertexSelect, 25, 26));
        dw[4] |= uint32_t(detail::u(LineStripListProvokingVertexSelect, 27, 28));
        dw[4] |= uint32_t(detail::u(TriangleStripListProvokingVertexSelect, 29, 30));
        dw[4] |= uint32_t(detail::u(LastPixelEnable, 31, 31));
        dw[5] |= uint32_t(detail::f(GlobalDepthOffsetConstant, 0));
        dw[6] |= uint32_t(detail::f(GlobalDepthOffsetScale, 0));
        dw[7] |= uint32_t(detail::f(GlobalDepthOffsetClamp, 0));
        dw[8] |= uint32_t(detail::st(Attribute[0], 0, 15));
        dw[8] |= uint32_t(detail::st(Attribute[1], 16, 31));
        dw[9] |= uint32_t(detail::st(Attribute[2], 0, 15));
        dw[9] |= uint32_t(detail::st(Attribute[3], 16, 31));
        dw[10] |= uint32_t(detail::st(Attribute[4], 0, 15));
        dw[10] |= uint32_t(detail::st(Attribute[5], 16, 31));
        dw[11] |= uint32_t(detail::st(Attribute[6], 0, 15));
        dw[11] |= uint32_t(detail::st(Attribute[7], 16, 31));
        dw[12] |= uint32_t(detail::st(Attribute[8], 0, 15));
        dw[12] |= uint32_t(detail::st(Attribute[9], 16, 31));
        dw[13] |= uint32_t(detail::st(Attribute[10], 0, 15));
        dw[13] |= uint32_t(detail::st(Attribute[11], 16, 31));
        dw[14] |= uint32_t(detail::st(Attribute[12], 0, 15));
        dw[14] |= uint32_t(detail::st(Attribute[13], 16, 31));
        dw[15] |= uint32_t(detail::st(Attribute[14], 0, 15));
        dw[15] |= uint32_t(detail::st(Attribute[15], 16, 31));
        dw[16] |= uint32_t(detail::u(PointSpriteTextureCoordinateEnable, 0, 31));
        dw[17] |= uint32_t(detail::u(ConstantInterpolationEnable, 0, 31));
        dw[18] |= uint32_t(detail::u(Attribute0WrapShortestEnables, 0, 3));
        dw[18] |= uint32_t(detail::u(Attribute1WrapShortestEnables, 4, 7));
        dw[18] |= uint32_t(detail::u(Attribute2WrapShortestEnables, 8, 11));
        dw[18] |= uint32_t(detail::u(Attribute3WrapShortestEnables, 12, 15));
        dw[18] |= uint32_t(detail::u(Attribute4WrapShortestEnables, 16, 19));
        dw[18] |= uint32_t(detail::u(Attribute5WrapShortestEnables, 20, 23));
        dw[18] |= uint32_t(detail::u(Attribute6WrapShortestEnables, 24, 27));
        dw[18] |= uint32_t(detail::u(Attribute7WrapShortestEnables, 28, 31));
        dw[19] |= uint32_t(detail::u(Attribute8WrapShortestEnables, 0, 3));
        dw[19] |= uint32_t(detail::u(Attribute9WrapShortestEnables, 4, 7));
        dw[19] |= uint32_t(detail::u(Attribute10WrapShortestEnables, 8, 11));
        dw[19] |= uint32_t(detail::u(Attribute11WrapShortestEnables, 12, 15));
        dw[19] |= uint32_t(detail::u(Attribute12WrapShortestEnables, 16, 19));
        dw[19] |= uint32_t(detail::u(Attribute13WrapShortestEnables, 20, 23));
        dw[19] |= uint32_t(detail::u(Attribute14WrapShortestEnables, 24, 27));
        dw[19] |= uint32_t(detail::u(Attribute15WrapShortestEnables, 28, 31));
    }
};

// instruction 3DSTATE_WM (gen60.xml)
struct T3DSTATE_WM {
    static constexpr uint32_t kLength = 9;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t FLOATING_POINT_MODE_IEEE745 = 0;
    static constexpr uint32_t FLOATING_POINT_MODE_Alternate = 1;
    static constexpr uint32_t High = 1;
    static constexpr uint32_t _05pixels = 0;
    static constexpr uint32_t _10pixels = 1;
    static constexpr uint32_t _20pixels = 2;
    static constexpr uint32_t _40pixels = 3;
    static constexpr uint32_t MSDISPMODE_PERSAMPLE = 0;
    static constexpr uint32_t MSDISPMODE_PERPIXEL = 1;
    static constexpr uint32_t MSRASTMODE_OFF_PIXEL = 0;
    static constexpr uint32_t MSRASTMODE_OFF_PATTERN = 1;
    static constexpr uint32_t MSRASTMODE_ON_PIXEL = 2;
    static constexpr uint32_t MSRASTMODE_ON_PATTERN = 3;
    static constexpr uint32_t RASTRULE_UPPER_LEFT = 0;
    static constexpr uint32_t RASTRULE_UPPER_RIGHT = 1;
    static constexpr uint32_t BIM_PERSPECTIVE_PIXEL = 1;
    static constexpr uint32_t BIM_PERSPECTIVE_CENTROID = 2;
    static constexpr uint32_t BIM_PERSPECTIVE_SAMPLE = 4;
    static constexpr uint32_t BIM_LINEAR_PIXEL = 8;
    static constexpr uint32_t BIM_LINEAR_CENTROID = 16;
    static constexpr uint32_t BIM_LINEAR_SAMPLE = 32;
    static constexpr uint32_t INTERP_PIXEL = 0;
    static constexpr uint32_t INTERP_CENTROID = 2;
    static constexpr uint32_t INTERP_SAMPLE = 3;
    static constexpr uint32_t POSOFFSET_NONE = 0;
    static constexpr uint32_t POSOFFSET_CENTROID = 2;
    static constexpr uint32_t POSOFFSET_SAMPLE = 3;
    uint32_t DWordLength = 7;
    uint32_t _3DCommandSubOpcode = 20;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t KernelStartPointer0 = 0;
    bool SoftwareExceptionEnable = false;
    bool MaskStackExceptionEnable = false;
    bool IllegalOpcodeExceptionEnable = false;
    uint32_t FloatingPointMode = 0;
    uint32_t ThreadPriority = 0;
    uint32_t BindingTableEntryCount = 0;
    uint32_t SamplerCount = 0;
    bool VectorMaskEnable = false;
    bool SingleProgramFlow = false;
    uint32_t PerThreadScratchSpace = 0;
    uint64_t ScratchSpaceBasePointer = 0;
    uint32_t DispatchGRFStartRegisterForConstantSetupData2 = 0;
    uint32_t DispatchGRFStartRegisterForConstantSetupData1 = 0;
    uint32_t DispatchGRFStartRegisterForConstantSetupData0 = 0;
    bool HierarchicalDepthBufferResolveEnable = false;
    bool DepthBufferResolveEnable = false;
    bool DepthBufferClear = false;
    bool StatisticsEnable = false;
    bool _8PixelDispatchEnable = false;
    bool _16PixelDispatchEnable = false;
    bool _32PixelDispatchEnable = false;
    bool DualSourceBlendEnable = false;
    bool PixelShaderUsesSourceW = false;
    bool oMaskPresenttoRenderTarget = false;
    bool LineStippleEnable = false;
    bool PolygonStippleEnable = false;
    uint32_t LineAntialiasingRegionWidth = 0;
    uint32_t LineEndCapAntialiasingRegionWidth = 0;
    bool ThreadDispatchEnable = false;
    bool PixelShaderUsesSourceDepth = false;
    bool PixelShaderComputedDepth = false;
    bool PixelShaderKillsPixel = false;
    bool LegacyDiamondLineRasterization = false;
    uint32_t MaximumNumberofThreads = 0;
    uint32_t MultisampleDispatchMode = 0;
    uint32_t MultisampleRasterizationMode = 0;
    uint32_t PointRasterizationRule = 0;
    uint32_t BarycentricInterpolationMode = 0;
    uint32_t PositionZWInterpolationMode = 0;
    uint32_t PositionXYOffsetSelect = 0;
    uint32_t NumberofSFOutputAttributes = 0;
    uint64_t KernelStartPointer1 = 0;
    uint64_t KernelStartPointer2 = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(KernelStartPointer0, 6, 31));
        dw[2] |= uint32_t(detail::u(SoftwareExceptionEnable, 7, 7));
        dw[2] |= uint32_t(detail::u(MaskStackExceptionEnable, 11, 11));
        dw[2] |= uint32_t(detail::u(IllegalOpcodeExceptionEnable, 13, 13));
        dw[2] |= uint32_t(detail::u(FloatingPointMode, 16, 16));
        dw[2] |= uint32_t(detail::u(ThreadPriority, 17, 17));
        dw[2] |= uint32_t(detail::u(BindingTableEntryCount, 18, 25));
        dw[2] |= uint32_t(detail::u(SamplerCount, 27, 29));
        dw[2] |= uint32_t(detail::u(VectorMaskEnable, 30, 30));
        dw[2] |= uint32_t(detail::u(SingleProgramFlow, 31, 31));
        dw[3] |= uint32_t(detail::u(PerThreadScratchSpace, 0, 3));
        dw[3] |= uint32_t(detail::a(ScratchSpaceBasePointer, 10, 31));
        dw[4] |= uint32_t(detail::u(DispatchGRFStartRegisterForConstantSetupData2, 0, 6));
        dw[4] |= uint32_t(detail::u(DispatchGRFStartRegisterForConstantSetupData1, 8, 14));
        dw[4] |= uint32_t(detail::u(DispatchGRFStartRegisterForConstantSetupData0, 16, 22));
        dw[4] |= uint32_t(detail::u(HierarchicalDepthBufferResolveEnable, 27, 27));
        dw[4] |= uint32_t(detail::u(DepthBufferResolveEnable, 28, 28));
        dw[4] |= uint32_t(detail::u(DepthBufferClear, 30, 30));
        dw[4] |= uint32_t(detail::u(StatisticsEnable, 31, 31));
        dw[5] |= uint32_t(detail::u(_8PixelDispatchEnable, 0, 0));
        dw[5] |= uint32_t(detail::u(_16PixelDispatchEnable, 1, 1));
        dw[5] |= uint32_t(detail::u(_32PixelDispatchEnable, 2, 2));
        dw[5] |= uint32_t(detail::u(DualSourceBlendEnable, 7, 7));
        dw[5] |= uint32_t(detail::u(PixelShaderUsesSourceW, 8, 8));
        dw[5] |= uint32_t(detail::u(oMaskPresenttoRenderTarget, 9, 9));
        dw[5] |= uint32_t(detail::u(LineStippleEnable, 11, 11));
        dw[5] |= uint32_t(detail::u(PolygonStippleEnable, 13, 13));
        dw[5] |= uint32_t(detail::u(LineAntialiasingRegionWidth, 14, 15));
        dw[5] |= uint32_t(detail::u(LineEndCapAntialiasingRegionWidth, 16, 17));
        dw[5] |= uint32_t(detail::u(ThreadDispatchEnable, 19, 19));
        dw[5] |= uint32_t(detail::u(PixelShaderUsesSourceDepth, 20, 20));
        dw[5] |= uint32_t(detail::u(PixelShaderComputedDepth, 21, 21));
        dw[5] |= uint32_t(detail::u(PixelShaderKillsPixel, 22, 22));
        dw[5] |= uint32_t(detail::u(LegacyDiamondLineRasterization, 23, 23));
        dw[5] |= uint32_t(detail::u(MaximumNumberofThreads, 25, 31));
        dw[6] |= uint32_t(detail::u(MultisampleDispatchMode, 0, 0));
        dw[6] |= uint32_t(detail::u(MultisampleRasterizationMode, 1, 2));
        dw[6] |= uint32_t(detail::u(PointRasterizationRule, 9, 9));
        dw[6] |= uint32_t(detail::u(BarycentricInterpolationMode, 10, 15));
        dw[6] |= uint32_t(detail::u(PositionZWInterpolationMode, 16, 17));
        dw[6] |= uint32_t(detail::u(PositionXYOffsetSelect, 18, 19));
        dw[6] |= uint32_t(detail::u(NumberofSFOutputAttributes, 20, 25));
        dw[7] |= uint32_t(detail::a(KernelStartPointer1, 6, 31));
        dw[8] |= uint32_t(detail::a(KernelStartPointer2, 6, 31));
    }
};

// instruction 3DSTATE_CC_STATE_POINTERS (gen60.xml)
struct T3DSTATE_CC_STATE_POINTERS {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 2;
    uint32_t _3DCommandSubOpcode = 14;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    bool BLEND_STATEChange = false;
    uint64_t PointertoBLEND_STATE = 0;
    bool DEPTH_STENCIL_STATEChange = false;
    uint64_t PointertoDEPTH_STENCIL_STATE = 0;
    bool ColorCalcStatePointerValid = false;
    uint64_t ColorCalcStatePointer = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(BLEND_STATEChange, 0, 0));
        dw[1] |= uint32_t(detail::a(PointertoBLEND_STATE, 6, 31));
        dw[2] |= uint32_t(detail::u(DEPTH_STENCIL_STATEChange, 0, 0));
        dw[2] |= uint32_t(detail::a(PointertoDEPTH_STENCIL_STATE, 6, 31));
        dw[3] |= uint32_t(detail::u(ColorCalcStatePointerValid, 0, 0));
        dw[3] |= uint32_t(detail::a(ColorCalcStatePointer, 6, 31));
    }
};

// instruction 3DSTATE_DEPTH_BUFFER (gen60.xml)
struct T3DSTATE_DEPTH_BUFFER {
    static constexpr uint32_t kLength = 7;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t D32_FLOAT_S8X24_UINT = 0;
    static constexpr uint32_t D32_FLOAT = 1;
    static constexpr uint32_t D24_UNORM_S8_UINT = 2;
    static constexpr uint32_t D24_UNORM_X8_UINT = 3;
    static constexpr uint32_t D16_UNORM = 5;
    static constexpr uint32_t NORMAL = 0;
    static constexpr uint32_t STR1 = 1;
    static constexpr uint32_t STR2 = 3;
    static constexpr uint32_t TILEWALK_YMAJOR = 1;
    static constexpr uint32_t SURFTYPE_1D = 0;
    static constexpr uint32_t SURFTYPE_2D = 1;
    static constexpr uint32_t SURFTYPE_3D = 2;
    static constexpr uint32_t SURFTYPE_CUBE = 3;
    static constexpr uint32_t SURFTYPE_NULL = 7;
    static constexpr uint32_t MIPLAYOUT_BELOW = 0;
    static constexpr uint32_t MIPLAYOUT_RIGHT = 1;
    uint32_t DWordLength = 5;
    uint32_t _3DCommandSubOpcode = 5;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t SurfacePitch = 0;
    uint32_t SurfaceFormat = 0;
    bool SeparateStencilBufferEnable = false;
    bool HierarchicalDepthBufferEnable = false;
    uint32_t SoftwareTiledRenderingMode = 0;
    uint32_t TileWalk = 0;
    bool TiledSurface = false;
    uint32_t SurfaceType = 0;
    uint64_t SurfaceBaseAddress = 0;
    uint32_t MIPMapLayoutMode = 0;
    uint32_t LOD = 0;
    uint32_t Width = 0;
    uint32_t Height = 0;
    uint32_t RenderTargetViewExtent = 0;
    uint32_t MinimumArrayElement = 0;
    uint32_t Depth = 0;
    int32_t DepthCoordinateOffsetX = 0;
    int32_t DepthCoordinateOffsetY = 0;
    uint32_t MOCS = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(SurfacePitch, 0, 16));
        dw[1] |= uint32_t(detail::u(SurfaceFormat, 18, 20));
        dw[1] |= uint32_t(detail::u(SeparateStencilBufferEnable, 21, 21));
        dw[1] |= uint32_t(detail::u(HierarchicalDepthBufferEnable, 22, 22));
        dw[1] |= uint32_t(detail::u(SoftwareTiledRenderingMode, 23, 24));
        dw[1] |= uint32_t(detail::u(TileWalk, 26, 26));
        dw[1] |= uint32_t(detail::u(TiledSurface, 27, 27));
        dw[1] |= uint32_t(detail::u(SurfaceType, 29, 31));
        dw[2] |= uint32_t(detail::a(SurfaceBaseAddress, 0, 31));
        dw[3] |= uint32_t(detail::u(MIPMapLayoutMode, 1, 1));
        dw[3] |= uint32_t(detail::u(LOD, 2, 5));
        dw[3] |= uint32_t(detail::u(Width, 6, 18));
        dw[3] |= uint32_t(detail::u(Height, 19, 31));
        dw[4] |= uint32_t(detail::u(RenderTargetViewExtent, 1, 9));
        dw[4] |= uint32_t(detail::u(MinimumArrayElement, 10, 20));
        dw[4] |= uint32_t(detail::u(Depth, 21, 31));
        dw[5] |= uint32_t(detail::i(DepthCoordinateOffsetX, 0, 15));
        dw[5] |= uint32_t(detail::i(DepthCoordinateOffsetY, 16, 31));
        dw[6] |= uint32_t(detail::u(MOCS, 27, 31));
    }
};

// instruction 3DSTATE_STENCIL_BUFFER (gen60.xml)
struct T3DSTATE_STENCIL_BUFFER {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 1;
    uint32_t _3DCommandSubOpcode = 14;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t SurfacePitch = 0;
    uint32_t MOCS = 0;
    uint64_t SurfaceBaseAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(SurfacePitch, 0, 16));
        dw[1] |= uint32_t(detail::u(MOCS, 25, 28));
        dw[2] |= uint32_t(detail::a(SurfaceBaseAddress, 0, 31));
    }
};

// instruction 3DSTATE_HIER_DEPTH_BUFFER (gen60.xml)
struct T3DSTATE_HIER_DEPTH_BUFFER {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 1;
    uint32_t _3DCommandSubOpcode = 15;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t SurfacePitch = 0;
    uint32_t MOCS = 0;
    uint64_t SurfaceBaseAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(SurfacePitch, 0, 16));
        dw[1] |= uint32_t(detail::u(MOCS, 25, 28));
        dw[2] |= uint32_t(detail::a(SurfaceBaseAddress, 0, 31));
    }
};

// instruction 3DSTATE_CLEAR_PARAMS (gen50.xml)
struct T3DSTATE_CLEAR_PARAMS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    bool DepthClearValueValid = false;
    uint32_t _3DCommandSubOpcode = 16;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t DepthClearValue = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(DepthClearValueValid, 15, 15));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(DepthClearValue, 0, 31));
    }
};

// instruction 3DSTATE_SCISSOR_STATE_POINTERS (gen60.xml)
struct T3DSTATE_SCISSOR_STATE_POINTERS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 15;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t ScissorRectPointer = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(ScissorRectPointer, 5, 31));
    }
};

// instruction 3DSTATE_DRAWING_RECTANGLE (gen40.xml)
struct T3DSTATE_DRAWING_RECTANGLE {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 2;
    uint32_t _3DCommandSubOpcode = 0;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t ClippedDrawingRectangleXMin = 0;
    uint32_t ClippedDrawingRectangleYMin = 0;
    uint32_t ClippedDrawingRectangleXMax = 0;
    uint32_t ClippedDrawingRectangleYMax = 0;
    int32_t DrawingRectangleOriginX = 0;
    int32_t DrawingRectangleOriginY = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(ClippedDrawingRectangleXMin, 0, 15));
        dw[1] |= uint32_t(detail::u(ClippedDrawingRectangleYMin, 16, 31));
        dw[2] |= uint32_t(detail::u(ClippedDrawingRectangleXMax, 0, 15));
        dw[2] |= uint32_t(detail::u(ClippedDrawingRectangleYMax, 16, 31));
        dw[3] |= uint32_t(detail::i(DrawingRectangleOriginX, 0, 15));
        dw[3] |= uint32_t(detail::i(DrawingRectangleOriginY, 16, 31));
    }
};

// instruction 3DSTATE_MULTISAMPLE (gen60.xml)
struct T3DSTATE_MULTISAMPLE {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t NUMSAMPLES_1 = 0;
    static constexpr uint32_t NUMSAMPLES_4 = 2;
    static constexpr uint32_t CENTER = 0;
    static constexpr uint32_t UL_CORNER = 1;
    uint32_t DWordLength = 1;
    uint32_t _3DCommandSubOpcode = 13;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t NumberofMultisamples = 0;
    uint32_t PixelLocation = 0;
    float Sample0YOffset = 0.0f;
    float Sample0XOffset = 0.0f;
    float Sample1YOffset = 0.0f;
    float Sample1XOffset = 0.0f;
    float Sample2YOffset = 0.0f;
    float Sample2XOffset = 0.0f;
    float Sample3YOffset = 0.0f;
    float Sample3XOffset = 0.0f;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(NumberofMultisamples, 1, 3));
        dw[1] |= uint32_t(detail::u(PixelLocation, 4, 4));
        dw[2] |= uint32_t(detail::uf(Sample0YOffset, 0, 3, 4));
        dw[2] |= uint32_t(detail::uf(Sample0XOffset, 4, 7, 4));
        dw[2] |= uint32_t(detail::uf(Sample1YOffset, 8, 11, 4));
        dw[2] |= uint32_t(detail::uf(Sample1XOffset, 12, 15, 4));
        dw[2] |= uint32_t(detail::uf(Sample2YOffset, 16, 19, 4));
        dw[2] |= uint32_t(detail::uf(Sample2XOffset, 20, 23, 4));
        dw[2] |= uint32_t(detail::uf(Sample3YOffset, 24, 27, 4));
        dw[2] |= uint32_t(detail::uf(Sample3XOffset, 28, 31, 4));
    }
};

// instruction 3DSTATE_SAMPLE_MASK (gen60.xml)
struct T3DSTATE_SAMPLE_MASK {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 24;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t SampleMask = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(SampleMask, 0, 3));
    }
};

// struct 3DSTATE_CONSTANT_BODY (gen60.xml)
struct T3DSTATE_CONSTANT_BODY {
    static constexpr uint32_t kLength = 4;
    uint32_t ConstantBuffer0ReadLength = 0;
    uint64_t PointertoConstantBuffer0 = 0;
    uint32_t ConstantBuffer1ReadLength = 0;
    uint64_t PointertoConstantBuffer1 = 0;
    uint32_t ConstantBuffer2ReadLength = 0;
    uint64_t PointertoConstantBuffer2 = 0;
    uint32_t ConstantBuffer3ReadLength = 0;
    uint64_t PointertoConstantBuffer3 = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(ConstantBuffer0ReadLength, 0, 4));
        dw[0] |= uint32_t(detail::a(PointertoConstantBuffer0, 5, 31));
        dw[1] |= uint32_t(detail::u(ConstantBuffer1ReadLength, 0, 4));
        dw[1] |= uint32_t(detail::a(PointertoConstantBuffer1, 5, 31));
        dw[2] |= uint32_t(detail::u(ConstantBuffer2ReadLength, 0, 4));
        dw[2] |= uint32_t(detail::a(PointertoConstantBuffer2, 5, 31));
        dw[3] |= uint32_t(detail::u(ConstantBuffer3ReadLength, 0, 4));
        dw[3] |= uint32_t(detail::a(PointertoConstantBuffer3, 5, 31));
    }
};

// instruction 3DSTATE_CONSTANT_VS (gen60.xml)
struct T3DSTATE_CONSTANT_VS {
    static constexpr uint32_t kLength = 5;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 3;
    uint32_t MOCS = 0;
    bool Buffer0Valid = false;
    bool Buffer1Valid = false;
    bool Buffer2Valid = false;
    bool Buffer3Valid = false;
    uint32_t _3DCommandSubOpcode = 21;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    T3DSTATE_CONSTANT_BODY ConstantBody{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        ConstantBody.pack(dw + 1);
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(MOCS, 8, 11));
        dw[0] |= uint32_t(detail::u(Buffer0Valid, 12, 12));
        dw[0] |= uint32_t(detail::u(Buffer1Valid, 13, 13));
        dw[0] |= uint32_t(detail::u(Buffer2Valid, 14, 14));
        dw[0] |= uint32_t(detail::u(Buffer3Valid, 15, 15));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction 3DSTATE_CONSTANT_GS (gen60.xml)
struct T3DSTATE_CONSTANT_GS {
    static constexpr uint32_t kLength = 5;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 3;
    uint32_t MOCS = 0;
    bool Buffer0Valid = false;
    bool Buffer1Valid = false;
    bool Buffer2Valid = false;
    bool Buffer3Valid = false;
    uint32_t _3DCommandSubOpcode = 22;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    T3DSTATE_CONSTANT_BODY ConstantBody{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        ConstantBody.pack(dw + 1);
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(MOCS, 8, 11));
        dw[0] |= uint32_t(detail::u(Buffer0Valid, 12, 12));
        dw[0] |= uint32_t(detail::u(Buffer1Valid, 13, 13));
        dw[0] |= uint32_t(detail::u(Buffer2Valid, 14, 14));
        dw[0] |= uint32_t(detail::u(Buffer3Valid, 15, 15));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction 3DSTATE_CONSTANT_PS (gen60.xml)
struct T3DSTATE_CONSTANT_PS {
    static constexpr uint32_t kLength = 5;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 3;
    uint32_t MOCS = 0;
    bool Buffer0Valid = false;
    bool Buffer1Valid = false;
    bool Buffer2Valid = false;
    bool Buffer3Valid = false;
    uint32_t _3DCommandSubOpcode = 23;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    T3DSTATE_CONSTANT_BODY ConstantBody{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        ConstantBody.pack(dw + 1);
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(MOCS, 8, 11));
        dw[0] |= uint32_t(detail::u(Buffer0Valid, 12, 12));
        dw[0] |= uint32_t(detail::u(Buffer1Valid, 13, 13));
        dw[0] |= uint32_t(detail::u(Buffer2Valid, 14, 14));
        dw[0] |= uint32_t(detail::u(Buffer3Valid, 15, 15));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction 3DSTATE_AA_LINE_PARAMETERS (gen45.xml)
struct T3DSTATE_AA_LINE_PARAMETERS {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 1;
    uint32_t _3DCommandSubOpcode = 10;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    float AACoverageSlope = 0.0f;
    float AACoverageBias = 0.0f;
    float AACoverageEndCapSlope = 0.0f;
    float AACoverageEndCapBias = 0.0f;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::uf(AACoverageSlope, 0, 7, 8));
        dw[1] |= uint32_t(detail::uf(AACoverageBias, 16, 23, 8));
        dw[2] |= uint32_t(detail::uf(AACoverageEndCapSlope, 0, 7, 8));
        dw[2] |= uint32_t(detail::uf(AACoverageEndCapBias, 16, 23, 8));
    }
};

// instruction 3DSTATE_POLY_STIPPLE_OFFSET (gen40.xml)
struct T3DSTATE_POLY_STIPPLE_OFFSET {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 6;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t PolygonStippleYOffset = 0;
    uint32_t PolygonStippleXOffset = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(PolygonStippleYOffset, 0, 4));
        dw[1] |= uint32_t(detail::u(PolygonStippleXOffset, 8, 12));
    }
};

// instruction 3DSTATE_POLY_STIPPLE_PATTERN (gen40.xml)
struct T3DSTATE_POLY_STIPPLE_PATTERN {
    static constexpr uint32_t kLength = 33;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 31;
    uint32_t _3DCommandSubOpcode = 7;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t PatternRow[32]{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(PatternRow[0], 0, 31));
        dw[2] |= uint32_t(detail::u(PatternRow[1], 0, 31));
        dw[3] |= uint32_t(detail::u(PatternRow[2], 0, 31));
        dw[4] |= uint32_t(detail::u(PatternRow[3], 0, 31));
        dw[5] |= uint32_t(detail::u(PatternRow[4], 0, 31));
        dw[6] |= uint32_t(detail::u(PatternRow[5], 0, 31));
        dw[7] |= uint32_t(detail::u(PatternRow[6], 0, 31));
        dw[8] |= uint32_t(detail::u(PatternRow[7], 0, 31));
        dw[9] |= uint32_t(detail::u(PatternRow[8], 0, 31));
        dw[10] |= uint32_t(detail::u(PatternRow[9], 0, 31));
        dw[11] |= uint32_t(detail::u(PatternRow[10], 0, 31));
        dw[12] |= uint32_t(detail::u(PatternRow[11], 0, 31));
        dw[13] |= uint32_t(detail::u(PatternRow[12], 0, 31));
        dw[14] |= uint32_t(detail::u(PatternRow[13], 0, 31));
        dw[15] |= uint32_t(detail::u(PatternRow[14], 0, 31));
        dw[16] |= uint32_t(detail::u(PatternRow[15], 0, 31));
        dw[17] |= uint32_t(detail::u(PatternRow[16], 0, 31));
        dw[18] |= uint32_t(detail::u(PatternRow[17], 0, 31));
        dw[19] |= uint32_t(detail::u(PatternRow[18], 0, 31));
        dw[20] |= uint32_t(detail::u(PatternRow[19], 0, 31));
        dw[21] |= uint32_t(detail::u(PatternRow[20], 0, 31));
        dw[22] |= uint32_t(detail::u(PatternRow[21], 0, 31));
        dw[23] |= uint32_t(detail::u(PatternRow[22], 0, 31));
        dw[24] |= uint32_t(detail::u(PatternRow[23], 0, 31));
        dw[25] |= uint32_t(detail::u(PatternRow[24], 0, 31));
        dw[26] |= uint32_t(detail::u(PatternRow[25], 0, 31));
        dw[27] |= uint32_t(detail::u(PatternRow[26], 0, 31));
        dw[28] |= uint32_t(detail::u(PatternRow[27], 0, 31));
        dw[29] |= uint32_t(detail::u(PatternRow[28], 0, 31));
        dw[30] |= uint32_t(detail::u(PatternRow[29], 0, 31));
        dw[31] |= uint32_t(detail::u(PatternRow[30], 0, 31));
        dw[32] |= uint32_t(detail::u(PatternRow[31], 0, 31));
    }
};

// instruction 3DSTATE_LINE_STIPPLE (gen60.xml)
struct T3DSTATE_LINE_STIPPLE {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 1;
    uint32_t _3DCommandSubOpcode = 8;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t LineStipplePattern = 0;
    uint32_t CurrentStippleIndex = 0;
    uint32_t CurrentRepeatCounter = 0;
    bool ModifyEnableCurrentRepeatCounterCurrentStippleIndex = false;
    uint32_t LineStippleRepeatCount = 0;
    float LineStippleInverseRepeatCount = 0.0f;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(LineStipplePattern, 0, 15));
        dw[1] |= uint32_t(detail::u(CurrentStippleIndex, 16, 19));
        dw[1] |= uint32_t(detail::u(CurrentRepeatCounter, 21, 29));
        dw[1] |= uint32_t(detail::u(ModifyEnableCurrentRepeatCounterCurrentStippleIndex, 31, 31));
        dw[2] |= uint32_t(detail::u(LineStippleRepeatCount, 0, 8));
        dw[2] |= uint32_t(detail::uf(LineStippleInverseRepeatCount, 16, 31, 13));
    }
};

// instruction 3DPRIMITIVE (gen60.xml)
struct T3DPRIMITIVE {
    static constexpr uint32_t kLength = 6;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t SEQUENTIAL = 0;
    static constexpr uint32_t RANDOM = 1;
    static constexpr uint32_t UNDEFINED = 0;
    static constexpr uint32_t noninstancedoperation = 1;
    uint32_t DWordLength = 4;
    uint32_t InternalVertexCount = 0;
    uint32_t PrimitiveTopologyType = 0;
    uint32_t VertexAccessType = 0;
    uint32_t _3DCommandSubOpcode = 0;
    uint32_t _3DCommandOpcode = 3;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t VertexCountPerInstance = 0;
    uint32_t StartVertexLocation = 0;
    uint32_t InstanceCount = 0;
    uint32_t StartInstanceLocation = 0;
    int32_t BaseVertexLocation = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(InternalVertexCount, 9, 9));
        dw[0] |= uint32_t(detail::u(PrimitiveTopologyType, 10, 14));
        dw[0] |= uint32_t(detail::u(VertexAccessType, 15, 15));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(VertexCountPerInstance, 0, 31));
        dw[2] |= uint32_t(detail::u(StartVertexLocation, 0, 31));
        dw[3] |= uint32_t(detail::u(InstanceCount, 0, 31));
        dw[4] |= uint32_t(detail::u(StartInstanceLocation, 0, 31));
        dw[5] |= uint32_t(detail::i(BaseVertexLocation, 0, 31));
    }
};

// instruction MEDIA_VFE_STATE (gen60.xml)
struct MEDIA_VFE_STATE {
    static constexpr uint32_t kLength = 8;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t Preemptonly_PRT = 0;
    static constexpr uint32_t MaintainingOpenGatewayForwardMsgCloseGatewayprotocollegacymode = 0;
    static constexpr uint32_t BypassingOpenGatewayCloseGatewayprotocol = 1;
    static constexpr uint32_t Maintainingtheexistingtimestampstate = 0;
    static constexpr uint32_t Resettingrelativetimerandlatchingtheglobaltimestamp = 1;
    static constexpr uint32_t StallingScoreboard = 0;
    static constexpr uint32_t Scoreboarddisabled = 0;
    static constexpr uint32_t Scoreboardenabled = 1;
    uint32_t DWordLength = 6;
    uint32_t SubOpcode = 0;
    uint32_t MediaCommandOpcode = 0;
    uint32_t Pipeline = 2;
    uint32_t CommandType = 3;
    uint32_t PerThreadScratchSpace = 0;
    uint64_t ScratchSpaceBasePointer = 0;
    uint32_t FastPreempt = 0;
    uint32_t BypassGatewayControl = 0;
    uint32_t ResetGatewayTimer = 0;
    uint32_t NumberofURBEntries = 0;
    uint32_t MaximumNumberofThreads = 0;
    uint32_t CURBEAllocationSize = 0;
    uint32_t URBEntryAllocationSize = 0;
    uint32_t ScoreboardMask = 0;
    uint32_t ScoreboardType = 0;
    uint32_t ScoreboardEnable = 0;
    int32_t Scoreboard0DeltaX = 0;
    int32_t Scoreboard0DeltaY = 0;
    int32_t Scoreboard1DeltaX = 0;
    int32_t Scoreboard1DeltaY = 0;
    int32_t Scoreboard2DeltaX = 0;
    int32_t Scoreboard2DeltaY = 0;
    int32_t Scoreboard3DeltaX = 0;
    int32_t Scoreboard3DeltaY = 0;
    int32_t Scoreboard4DeltaX = 0;
    int32_t Scoreboard4DeltaY = 0;
    int32_t Scoreboard5DeltaX = 0;
    int32_t Scoreboard5DeltaY = 0;
    int32_t Scoreboard6DeltaX = 0;
    int32_t Scoreboard6DeltaY = 0;
    int32_t Scoreboard7DeltaX = 0;
    int32_t Scoreboard7DeltaY = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 15));
        dw[0] |= uint32_t(detail::u(SubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(MediaCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(Pipeline, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(PerThreadScratchSpace, 0, 3));
        dw[1] |= uint32_t(detail::a(ScratchSpaceBasePointer, 10, 31));
        dw[2] |= uint32_t(detail::u(FastPreempt, 5, 5));
        dw[2] |= uint32_t(detail::u(BypassGatewayControl, 6, 6));
        dw[2] |= uint32_t(detail::u(ResetGatewayTimer, 7, 7));
        dw[2] |= uint32_t(detail::u(NumberofURBEntries, 8, 15));
        dw[2] |= uint32_t(detail::u(MaximumNumberofThreads, 16, 31));
        dw[4] |= uint32_t(detail::u(CURBEAllocationSize, 0, 15));
        dw[4] |= uint32_t(detail::u(URBEntryAllocationSize, 16, 31));
        dw[5] |= uint32_t(detail::u(ScoreboardMask, 0, 7));
        dw[5] |= uint32_t(detail::u(ScoreboardType, 30, 30));
        dw[5] |= uint32_t(detail::u(ScoreboardEnable, 31, 31));
        dw[6] |= uint32_t(detail::i(Scoreboard0DeltaX, 0, 3));
        dw[6] |= uint32_t(detail::i(Scoreboard0DeltaY, 4, 7));
        dw[6] |= uint32_t(detail::i(Scoreboard1DeltaX, 8, 11));
        dw[6] |= uint32_t(detail::i(Scoreboard1DeltaY, 12, 15));
        dw[6] |= uint32_t(detail::i(Scoreboard2DeltaX, 16, 19));
        dw[6] |= uint32_t(detail::i(Scoreboard2DeltaY, 20, 23));
        dw[6] |= uint32_t(detail::i(Scoreboard3DeltaX, 24, 27));
        dw[6] |= uint32_t(detail::i(Scoreboard3DeltaY, 28, 31));
        dw[7] |= uint32_t(detail::i(Scoreboard4DeltaX, 0, 3));
        dw[7] |= uint32_t(detail::i(Scoreboard4DeltaY, 4, 7));
        dw[7] |= uint32_t(detail::i(Scoreboard5DeltaX, 8, 11));
        dw[7] |= uint32_t(detail::i(Scoreboard5DeltaY, 12, 15));
        dw[7] |= uint32_t(detail::i(Scoreboard6DeltaX, 16, 19));
        dw[7] |= uint32_t(detail::i(Scoreboard6DeltaY, 20, 23));
        dw[7] |= uint32_t(detail::i(Scoreboard7DeltaX, 24, 27));
        dw[7] |= uint32_t(detail::i(Scoreboard7DeltaY, 28, 31));
    }
};

// instruction MEDIA_CURBE_LOAD (gen60.xml)
struct MEDIA_CURBE_LOAD {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 2;
    uint32_t SubOpcode = 1;
    uint32_t MediaCommandOpcode = 0;
    uint32_t Pipeline = 2;
    uint32_t CommandType = 3;
    uint32_t CURBETotalDataLength = 0;
    uint32_t CURBEDataStartAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 15));
        dw[0] |= uint32_t(detail::u(SubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(MediaCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(Pipeline, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[2] |= uint32_t(detail::u(CURBETotalDataLength, 0, 16));
        dw[3] |= uint32_t(detail::u(CURBEDataStartAddress, 0, 31));
    }
};

// instruction MEDIA_INTERFACE_DESCRIPTOR_LOAD (gen60.xml)
struct MEDIA_INTERFACE_DESCRIPTOR_LOAD {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 2;
    uint32_t SubOpcode = 2;
    uint32_t MediaCommandOpcode = 0;
    uint32_t Pipeline = 2;
    uint32_t CommandType = 3;
    uint32_t InterfaceDescriptorTotalLength = 0;
    uint64_t InterfaceDescriptorDataStartAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 15));
        dw[0] |= uint32_t(detail::u(SubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(MediaCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(Pipeline, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[2] |= uint32_t(detail::u(InterfaceDescriptorTotalLength, 0, 16));
        dw[3] |= uint32_t(detail::a(InterfaceDescriptorDataStartAddress, 0, 31));
    }
};

// instruction MEDIA_STATE_FLUSH (gen60.xml)
struct MEDIA_STATE_FLUSH {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t NotWaiting = 0;
    static constexpr uint32_t Waiting = 1;
    uint32_t DWordLength = 0;
    uint32_t SubOpcode = 4;
    uint32_t MediaCommandOpcode = 0;
    uint32_t Pipeline = 2;
    uint32_t CommandType = 3;
    uint32_t BarrierMask = 0;
    uint32_t ThreadCountWaterMark = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 15));
        dw[0] |= uint32_t(detail::u(SubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(MediaCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(Pipeline, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(BarrierMask, 0, 15));
        dw[1] |= uint32_t(detail::u(ThreadCountWaterMark, 16, 23));
    }
};

// struct RENDER_SURFACE_STATE (gen60.xml)
struct RENDER_SURFACE_STATE {
    static constexpr uint32_t kLength = 6;
    static constexpr uint32_t NORMAL_MODE = 0;
    static constexpr uint32_t PROGRESSIVE_FRAME = 2;
    static constexpr uint32_t INTERLACED_FRAME = 3;
    static constexpr uint32_t WRITE_ONLY = 0;
    static constexpr uint32_t READ_WRITE = 1;
    static constexpr uint32_t CUBE_REPLICATE = 0;
    static constexpr uint32_t CUBE_AVERAGE = 1;
    static constexpr uint32_t MIPLAYOUT_BELOW = 0;
    static constexpr uint32_t MIPLAYOUT_RIGHT = 1;
    static constexpr uint32_t DATA_RETURN_FLOAT32 = 0;
    static constexpr uint32_t SURFTYPE_1D = 0;
    static constexpr uint32_t SURFTYPE_2D = 1;
    static constexpr uint32_t SURFTYPE_3D = 2;
    static constexpr uint32_t SURFTYPE_CUBE = 3;
    static constexpr uint32_t SURFTYPE_BUFFER = 4;
    static constexpr uint32_t SURFTYPE_NULL = 7;
    static constexpr uint32_t RTROTATE_0DEG = 0;
    static constexpr uint32_t RTROTATE_90DEG = 1;
    static constexpr uint32_t RTROTATE_270DEG = 3;
    static constexpr uint32_t TILEWALK_XMAJOR = 0;
    static constexpr uint32_t TILEWALK_YMAJOR = 1;
    static constexpr uint32_t MULTISAMPLECOUNT_1 = 0;
    static constexpr uint32_t MULTISAMPLECOUNT_4 = 2;
    static constexpr uint32_t VALIGN_2 = 0;
    static constexpr uint32_t VALIGN_4 = 1;
    bool CubeFaceEnablePositiveZ = false;
    bool CubeFaceEnableNegativeZ = false;
    bool CubeFaceEnablePositiveY = false;
    bool CubeFaceEnableNegativeY = false;
    bool CubeFaceEnablePositiveX = false;
    bool CubeFaceEnableNegativeX = false;
    uint32_t MediaBoundaryPixelMode = 0;
    uint32_t RenderCacheReadWriteMode = 0;
    uint32_t CubeMapCornerMode = 0;
    uint32_t MIPMapLayoutMode = 0;
    uint32_t VerticalLineStrideOffset = 0;
    uint32_t VerticalLineStride = 0;
    uint32_t SurfaceFormat = 0;
    uint32_t DataReturnFormat = 0;
    uint32_t SurfaceType = 0;
    uint64_t SurfaceBaseAddress = 0;
    uint32_t RenderTargetRotation = 0;
    uint32_t MIPCountLOD = 0;
    uint32_t Width = 0;
    uint32_t Height = 0;
    uint32_t TileWalk = 0;
    bool TiledSurface = false;
    uint32_t SurfacePitch = 0;
    uint32_t Depth = 0;
    uint32_t MultisamplePositionPaletteIndex = 0;
    uint32_t NumberofMultisamples = 0;
    uint32_t RenderTargetViewExtent = 0;
    uint32_t MinimumArrayElement = 0;
    uint32_t SurfaceMinLOD = 0;
    uint32_t MOCS = 0;
    uint32_t YOffset = 0;
    uint32_t SurfaceVerticalAlignment = 0;
    uint32_t XOffset = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(CubeFaceEnablePositiveZ, 0, 0));
        dw[0] |= uint32_t(detail::u(CubeFaceEnableNegativeZ, 1, 1));
        dw[0] |= uint32_t(detail::u(CubeFaceEnablePositiveY, 2, 2));
        dw[0] |= uint32_t(detail::u(CubeFaceEnableNegativeY, 3, 3));
        dw[0] |= uint32_t(detail::u(CubeFaceEnablePositiveX, 4, 4));
        dw[0] |= uint32_t(detail::u(CubeFaceEnableNegativeX, 5, 5));
        dw[0] |= uint32_t(detail::u(MediaBoundaryPixelMode, 6, 7));
        dw[0] |= uint32_t(detail::u(RenderCacheReadWriteMode, 8, 8));
        dw[0] |= uint32_t(detail::u(CubeMapCornerMode, 9, 9));
        dw[0] |= uint32_t(detail::u(MIPMapLayoutMode, 10, 10));
        dw[0] |= uint32_t(detail::u(VerticalLineStrideOffset, 11, 11));
        dw[0] |= uint32_t(detail::u(VerticalLineStride, 12, 12));
        dw[0] |= uint32_t(detail::u(SurfaceFormat, 18, 26));
        dw[0] |= uint32_t(detail::u(DataReturnFormat, 27, 27));
        dw[0] |= uint32_t(detail::u(SurfaceType, 29, 31));
        dw[1] |= uint32_t(detail::a(SurfaceBaseAddress, 0, 31));
        dw[2] |= uint32_t(detail::u(RenderTargetRotation, 0, 1));
        dw[2] |= uint32_t(detail::u(MIPCountLOD, 2, 5));
        dw[2] |= uint32_t(detail::u(Width, 6, 18));
        dw[2] |= uint32_t(detail::u(Height, 19, 31));
        dw[3] |= uint32_t(detail::u(TileWalk, 0, 0));
        dw[3] |= uint32_t(detail::u(TiledSurface, 1, 1));
        dw[3] |= uint32_t(detail::u(SurfacePitch, 3, 19));
        dw[3] |= uint32_t(detail::u(Depth, 21, 31));
        dw[4] |= uint32_t(detail::u(MultisamplePositionPaletteIndex, 0, 2));
        dw[4] |= uint32_t(detail::u(NumberofMultisamples, 4, 6));
        dw[4] |= uint32_t(detail::u(RenderTargetViewExtent, 8, 16));
        dw[4] |= uint32_t(detail::u(MinimumArrayElement, 17, 27));
        dw[4] |= uint32_t(detail::u(SurfaceMinLOD, 28, 31));
        dw[5] |= uint32_t(detail::u(MOCS, 16, 19));
        dw[5] |= uint32_t(detail::u(YOffset, 20, 23));
        dw[5] |= uint32_t(detail::u(SurfaceVerticalAlignment, 24, 24));
        dw[5] |= uint32_t(detail::u(XOffset, 25, 31));
    }
};

// struct SAMPLER_STATE (gen60.xml)
struct SAMPLER_STATE {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t PREFILTEROP_ALWAYS = 0;
    static constexpr uint32_t PREFILTEROP_NEVER = 1;
    static constexpr uint32_t PREFILTEROP_LESS = 2;
    static constexpr uint32_t PREFILTEROP_EQUAL = 3;
    static constexpr uint32_t PREFILTEROP_LEQUAL = 4;
    static constexpr uint32_t PREFILTEROP_GREATER = 5;
    static constexpr uint32_t PREFILTEROP_NOTEQUAL = 6;
    static constexpr uint32_t PREFILTEROP_GEQUAL = 7;
    static constexpr uint32_t MAPFILTER_NEAREST = 0;
    static constexpr uint32_t MAPFILTER_LINEAR = 1;
    static constexpr uint32_t MAPFILTER_ANISOTROPIC = 2;
    static constexpr uint32_t MAPFILTER_MONO = 6;
    static constexpr uint32_t MIPFILTER_NONE = 0;
    static constexpr uint32_t MIPFILTER_NEAREST = 1;
    static constexpr uint32_t MIPFILTER_LINEAR = 3;
    static constexpr uint32_t MIN_MAG_EQ = 0;
    static constexpr uint32_t MIN_MAG_NEQ = 1;
    static constexpr uint32_t CLAMP_ENABLE_OGL = 1;
    static constexpr uint32_t DX10OGL = 0;
    static constexpr uint32_t DX9 = 1;
    static constexpr uint32_t CUBECTRLMODE_PROGRAMMED = 0;
    static constexpr uint32_t CUBECTRLMODE_OVERRIDE = 1;
    static constexpr uint32_t RATIO21 = 0;
    static constexpr uint32_t RATIO41 = 1;
    static constexpr uint32_t RATIO61 = 2;
    static constexpr uint32_t RATIO81 = 3;
    static constexpr uint32_t RATIO101 = 4;
    static constexpr uint32_t RATIO121 = 5;
    static constexpr uint32_t RATIO141 = 6;
    static constexpr uint32_t RATIO161 = 7;
    static constexpr uint32_t KEYFILTER_KILL_ON_ANY_MATCH = 0;
    static constexpr uint32_t KEYFILTER_REPLACE_BLACK = 1;
    uint32_t ShadowFunction = 0;
    float TextureLODBias = 0.0f;
    uint32_t MinModeFilter = 0;
    uint32_t MagModeFilter = 0;
    uint32_t MipModeFilter = 0;
    float BaseMipLevel = 0.0f;
    uint32_t MinandMagStateNotEqual = 0;
    uint32_t LODPreClampEnable = 0;
    uint32_t TextureBorderColorMode = 0;
    bool SamplerDisable = false;
    uint32_t TCZAddressControlMode = 0;
    uint32_t TCYAddressControlMode = 0;
    uint32_t TCXAddressControlMode = 0;
    uint32_t CubeSurfaceControlMode = 0;
    float MaxLOD = 0.0f;
    float MinLOD = 0.0f;
    uint64_t BorderColorPointer = 0;
    bool NonnormalizedCoordinateEnable = false;
    bool RAddressMinFilterRoundingEnable = false;
    bool RAddressMagFilterRoundingEnable = false;
    bool VAddressMinFilterRoundingEnable = false;
    bool VAddressMagFilterRoundingEnable = false;
    bool UAddressMinFilterRoundingEnable = false;
    bool UAddressMagFilterRoundingEnable = false;
    uint32_t MaximumAnisotropy = 0;
    uint32_t ChromaKeyMode = 0;
    uint32_t ChromaKeyIndex = 0;
    bool ChromaKeyEnable = false;
    uint32_t MonochromeFilterWidth = 0;
    uint32_t MonochromeFilterHeightReserved = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(ShadowFunction, 0, 2));
        dw[0] |= uint32_t(detail::sf(TextureLODBias, 3, 13, 6));
        dw[0] |= uint32_t(detail::u(MinModeFilter, 14, 16));
        dw[0] |= uint32_t(detail::u(MagModeFilter, 17, 19));
        dw[0] |= uint32_t(detail::u(MipModeFilter, 20, 21));
        dw[0] |= uint32_t(detail::uf(BaseMipLevel, 22, 26, 1));
        dw[0] |= uint32_t(detail::u(MinandMagStateNotEqual, 27, 27));
        dw[0] |= uint32_t(detail::u(LODPreClampEnable, 28, 28));
        dw[0] |= uint32_t(detail::u(TextureBorderColorMode, 29, 29));
        dw[0] |= uint32_t(detail::u(SamplerDisable, 31, 31));
        dw[1] |= uint32_t(detail::u(TCZAddressControlMode, 0, 2));
        dw[1] |= uint32_t(detail::u(TCYAddressControlMode, 3, 5));
        dw[1] |= uint32_t(detail::u(TCXAddressControlMode, 6, 8));
        dw[1] |= uint32_t(detail::u(CubeSurfaceControlMode, 9, 9));
        dw[1] |= uint32_t(detail::uf(MaxLOD, 12, 21, 6));
        dw[1] |= uint32_t(detail::uf(MinLOD, 22, 31, 6));
        dw[2] |= uint32_t(detail::a(BorderColorPointer, 5, 31));
        dw[3] |= uint32_t(detail::u(NonnormalizedCoordinateEnable, 0, 0));
        dw[3] |= uint32_t(detail::u(RAddressMinFilterRoundingEnable, 13, 13));
        dw[3] |= uint32_t(detail::u(RAddressMagFilterRoundingEnable, 14, 14));
        dw[3] |= uint32_t(detail::u(VAddressMinFilterRoundingEnable, 15, 15));
        dw[3] |= uint32_t(detail::u(VAddressMagFilterRoundingEnable, 16, 16));
        dw[3] |= uint32_t(detail::u(UAddressMinFilterRoundingEnable, 17, 17));
        dw[3] |= uint32_t(detail::u(UAddressMagFilterRoundingEnable, 18, 18));
        dw[3] |= uint32_t(detail::u(MaximumAnisotropy, 19, 21));
        dw[3] |= uint32_t(detail::u(ChromaKeyMode, 22, 22));
        dw[3] |= uint32_t(detail::u(ChromaKeyIndex, 23, 24));
        dw[3] |= uint32_t(detail::u(ChromaKeyEnable, 25, 25));
        dw[3] |= uint32_t(detail::u(MonochromeFilterWidth, 26, 28));
        dw[3] |= uint32_t(detail::u(MonochromeFilterHeightReserved, 29, 31));
    }
};

// struct SAMPLER_BORDER_COLOR_STATE (gen50.xml)
struct SAMPLER_BORDER_COLOR_STATE {
    static constexpr uint32_t kLength = 12;
    uint32_t BorderColorUnormRed = 0;
    uint32_t BorderColorUnormGreen = 0;
    uint32_t BorderColorUnormBlue = 0;
    uint32_t BorderColorUnormAlpha = 0;
    float BorderColorFloatRed = 0.0f;
    float BorderColorFloatGreen = 0.0f;
    float BorderColorFloatBlue = 0.0f;
    float BorderColorFloatAlpha = 0.0f;
    uint32_t BorderColorFloat16Red = 0;
    uint32_t BorderColorFloat16Green = 0;
    uint32_t BorderColorFloat16Blue = 0;
    uint32_t BorderColorFloat16Alpha = 0;
    uint32_t BorderColorUnorm16Red = 0;
    uint32_t BorderColorUnorm16Green = 0;
    uint32_t BorderColorUnorm16Blue = 0;
    uint32_t BorderColorUnorm16Alpha = 0;
    int32_t BorderColorSnorm16Red = 0;
    int32_t BorderColorSnorm16Green = 0;
    int32_t BorderColorSnorm16Blue = 0;
    int32_t BorderColorSnorm16Alpha = 0;
    int32_t BorderColorSnorm8Red = 0;
    int32_t BorderColorSnorm8Green = 0;
    int32_t BorderColorSnorm8Blue = 0;
    int32_t BorderColorSnorm8Alpha = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(BorderColorUnormRed, 0, 7));
        dw[0] |= uint32_t(detail::u(BorderColorUnormGreen, 8, 15));
        dw[0] |= uint32_t(detail::u(BorderColorUnormBlue, 16, 23));
        dw[0] |= uint32_t(detail::u(BorderColorUnormAlpha, 24, 31));
        dw[1] |= uint32_t(detail::f(BorderColorFloatRed, 0));
        dw[2] |= uint32_t(detail::f(BorderColorFloatGreen, 0));
        dw[3] |= uint32_t(detail::f(BorderColorFloatBlue, 0));
        dw[4] |= uint32_t(detail::f(BorderColorFloatAlpha, 0));
        dw[5] |= uint32_t(detail::u(BorderColorFloat16Red, 0, 15));
        dw[5] |= uint32_t(detail::u(BorderColorFloat16Green, 16, 31));
        dw[6] |= uint32_t(detail::u(BorderColorFloat16Blue, 0, 15));
        dw[6] |= uint32_t(detail::u(BorderColorFloat16Alpha, 16, 31));
        dw[7] |= uint32_t(detail::u(BorderColorUnorm16Red, 0, 15));
        dw[7] |= uint32_t(detail::u(BorderColorUnorm16Green, 16, 31));
        dw[8] |= uint32_t(detail::u(BorderColorUnorm16Blue, 0, 15));
        dw[8] |= uint32_t(detail::u(BorderColorUnorm16Alpha, 16, 31));
        dw[9] |= uint32_t(detail::i(BorderColorSnorm16Red, 0, 15));
        dw[9] |= uint32_t(detail::i(BorderColorSnorm16Green, 16, 31));
        dw[10] |= uint32_t(detail::i(BorderColorSnorm16Blue, 0, 15));
        dw[10] |= uint32_t(detail::i(BorderColorSnorm16Alpha, 16, 31));
        dw[11] |= uint32_t(detail::i(BorderColorSnorm8Red, 0, 7));
        dw[11] |= uint32_t(detail::i(BorderColorSnorm8Green, 8, 15));
        dw[11] |= uint32_t(detail::i(BorderColorSnorm8Blue, 16, 23));
        dw[11] |= uint32_t(detail::i(BorderColorSnorm8Alpha, 24, 31));
    }
};

// struct BINDING_TABLE_STATE (gen60.xml)
struct BINDING_TABLE_STATE {
    static constexpr uint32_t kLength = 1;
    uint64_t SurfaceStatePointer = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::a(SurfaceStatePointer, 5, 31));
    }
};

// struct CC_VIEWPORT (gen40.xml)
struct CC_VIEWPORT {
    static constexpr uint32_t kLength = 2;
    float MinimumDepth = 0.0f;
    float MaximumDepth = 0.0f;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::f(MinimumDepth, 0));
        dw[1] |= uint32_t(detail::f(MaximumDepth, 0));
    }
};

// struct SCISSOR_RECT (gen40.xml)
struct SCISSOR_RECT {
    static constexpr uint32_t kLength = 2;
    uint32_t ScissorRectangleXMin = 0;
    uint32_t ScissorRectangleYMin = 0;
    uint32_t ScissorRectangleXMax = 0;
    uint32_t ScissorRectangleYMax = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(ScissorRectangleXMin, 0, 15));
        dw[0] |= uint32_t(detail::u(ScissorRectangleYMin, 16, 31));
        dw[1] |= uint32_t(detail::u(ScissorRectangleXMax, 0, 15));
        dw[1] |= uint32_t(detail::u(ScissorRectangleYMax, 16, 31));
    }
};

// struct BLEND_STATE_ENTRY (gen60.xml)
struct BLEND_STATE_ENTRY {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t COLORCLAMP_UNORM = 0;
    static constexpr uint32_t COLORCLAMP_SNORM = 1;
    static constexpr uint32_t COLORCLAMP_RTFORMAT = 2;
    uint32_t DestinationBlendFactor = 0;
    uint32_t SourceBlendFactor = 0;
    uint32_t ColorBlendFunction = 0;
    uint32_t DestinationAlphaBlendFactor = 0;
    uint32_t SourceAlphaBlendFactor = 0;
    uint32_t AlphaBlendFunction = 0;
    bool IndependentAlphaBlendEnable = false;
    bool ColorBufferBlendEnable = false;
    bool PostBlendColorClampEnable = false;
    bool PreBlendColorClampEnable = false;
    uint32_t ColorClampRange = 0;
    uint32_t YDitherOffset = 0;
    uint32_t XDitherOffset = 0;
    bool ColorDitherEnable = false;
    uint32_t AlphaTestFunction = 0;
    bool AlphaTestEnable = false;
    uint32_t LogicOpFunction = 0;
    bool LogicOpEnable = false;
    bool WriteDisableBlue = false;
    bool WriteDisableGreen = false;
    bool WriteDisableRed = false;
    bool WriteDisableAlpha = false;
    bool AlphaToCoverageDitherEnable = false;
    bool AlphaToOneEnable = false;
    bool AlphaToCoverageEnable = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DestinationBlendFactor, 0, 4));
        dw[0] |= uint32_t(detail::u(SourceBlendFactor, 5, 9));
        dw[0] |= uint32_t(detail::u(ColorBlendFunction, 11, 13));
        dw[0] |= uint32_t(detail::u(DestinationAlphaBlendFactor, 15, 19));
        dw[0] |= uint32_t(detail::u(SourceAlphaBlendFactor, 20, 24));
        dw[0] |= uint32_t(detail::u(AlphaBlendFunction, 26, 28));
        dw[0] |= uint32_t(detail::u(IndependentAlphaBlendEnable, 30, 30));
        dw[0] |= uint32_t(detail::u(ColorBufferBlendEnable, 31, 31));
        dw[1] |= uint32_t(detail::u(PostBlendColorClampEnable, 0, 0));
        dw[1] |= uint32_t(detail::u(PreBlendColorClampEnable, 1, 1));
        dw[1] |= uint32_t(detail::u(ColorClampRange, 2, 3));
        dw[1] |= uint32_t(detail::u(YDitherOffset, 8, 9));
        dw[1] |= uint32_t(detail::u(XDitherOffset, 10, 11));
        dw[1] |= uint32_t(detail::u(ColorDitherEnable, 12, 12));
        dw[1] |= uint32_t(detail::u(AlphaTestFunction, 13, 15));
        dw[1] |= uint32_t(detail::u(AlphaTestEnable, 16, 16));
        dw[1] |= uint32_t(detail::u(LogicOpFunction, 18, 21));
        dw[1] |= uint32_t(detail::u(LogicOpEnable, 22, 22));
        dw[1] |= uint32_t(detail::u(WriteDisableBlue, 24, 24));
        dw[1] |= uint32_t(detail::u(WriteDisableGreen, 25, 25));
        dw[1] |= uint32_t(detail::u(WriteDisableRed, 26, 26));
        dw[1] |= uint32_t(detail::u(WriteDisableAlpha, 27, 27));
        dw[1] |= uint32_t(detail::u(AlphaToCoverageDitherEnable, 29, 29));
        dw[1] |= uint32_t(detail::u(AlphaToOneEnable, 30, 30));
        dw[1] |= uint32_t(detail::u(AlphaToCoverageEnable, 31, 31));
    }
};

// struct BLEND_STATE (gen60.xml)
struct BLEND_STATE {
    static constexpr uint32_t kLength = 0;
    // variable length: 64-bit elements from dword 0 bit 0, appended by the caller:
    //   Entry (bits 0..63, BLEND_STATE_ENTRY)
    void pack(uint32_t*) const {}
};

// struct COLOR_CALC_STATE (gen60.xml)
struct COLOR_CALC_STATE {
    static constexpr uint32_t kLength = 6;
    static constexpr uint32_t ALPHATEST_UNORM8 = 0;
    static constexpr uint32_t ALPHATEST_FLOAT32 = 1;
    uint32_t AlphaTestFormat = 0;
    bool RoundDisableFunctionDisable = false;
    uint32_t BackfaceStencilReferenceValue = 0;
    uint32_t StencilReferenceValue = 0;
    uint32_t AlphaReferenceValueAsUNORM8 = 0;
    float AlphaReferenceValueAsFLOAT32 = 0.0f;
    float BlendConstantColorRed = 0.0f;
    float BlendConstantColorGreen = 0.0f;
    float BlendConstantColorBlue = 0.0f;
    float BlendConstantColorAlpha = 0.0f;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(AlphaTestFormat, 0, 0));
        dw[0] |= uint32_t(detail::u(RoundDisableFunctionDisable, 15, 15));
        dw[0] |= uint32_t(detail::u(BackfaceStencilReferenceValue, 16, 23));
        dw[0] |= uint32_t(detail::u(StencilReferenceValue, 24, 31));
        dw[1] |= uint32_t(detail::u(AlphaReferenceValueAsUNORM8, 0, 31));
        dw[1] |= uint32_t(detail::f(AlphaReferenceValueAsFLOAT32, 0));
        dw[2] |= uint32_t(detail::f(BlendConstantColorRed, 0));
        dw[3] |= uint32_t(detail::f(BlendConstantColorGreen, 0));
        dw[4] |= uint32_t(detail::f(BlendConstantColorBlue, 0));
        dw[5] |= uint32_t(detail::f(BlendConstantColorAlpha, 0));
    }
};

// struct INTERFACE_DESCRIPTOR_DATA (gen60.xml)
struct INTERFACE_DESCRIPTOR_DATA {
    static constexpr uint32_t kLength = 8;
    static constexpr uint32_t IEEE754 = 0;
    static constexpr uint32_t Alternate = 1;
    static constexpr uint32_t NormalPriority = 0;
    static constexpr uint32_t HighPriority = 1;
    static constexpr uint32_t Nosamplersused = 0;
    static constexpr uint32_t Between1and4samplersused = 1;
    static constexpr uint32_t Between5and8samplersused = 2;
    static constexpr uint32_t Between9and12samplersused = 3;
    static constexpr uint32_t Between13and16samplersused = 4;
    uint64_t KernelStartPointer = 0;
    bool SoftwareExceptionEnable = false;
    bool MaskStackExceptionEnable = false;
    bool IllegalOpcodeExceptionEnable = false;
    uint32_t FloatingPointMode = 0;
    uint32_t ThreadPriority = 0;
    bool SingleProgramFlow = false;
    uint32_t SamplerCount = 0;
    uint64_t SamplerStatePointer = 0;
    uint32_t BindingTableEntryCount = 0;
    uint64_t BindingTablePointer = 0;
    uint32_t ConstantURBEntryReadOffset = 0;
    uint32_t ConstantURBEntryReadLength = 0;
    uint32_t BarrierID = 0;
    uint32_t BarrierReturnByte = 0;
    uint32_t BarrierReturnGRFOffset = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::a(KernelStartPointer, 6, 31));
        dw[1] |= uint32_t(detail::u(SoftwareExceptionEnable, 7, 7));
        dw[1] |= uint32_t(detail::u(MaskStackExceptionEnable, 11, 11));
        dw[1] |= uint32_t(detail::u(IllegalOpcodeExceptionEnable, 13, 13));
        dw[1] |= uint32_t(detail::u(FloatingPointMode, 16, 16));
        dw[1] |= uint32_t(detail::u(ThreadPriority, 17, 17));
        dw[1] |= uint32_t(detail::u(SingleProgramFlow, 18, 18));
        dw[2] |= uint32_t(detail::u(SamplerCount, 2, 4));
        dw[2] |= uint32_t(detail::a(SamplerStatePointer, 5, 31));
        dw[3] |= uint32_t(detail::u(BindingTableEntryCount, 0, 4));
        dw[3] |= uint32_t(detail::a(BindingTablePointer, 5, 31));
        dw[4] |= uint32_t(detail::u(ConstantURBEntryReadOffset, 0, 15));
        dw[4] |= uint32_t(detail::u(ConstantURBEntryReadLength, 16, 31));
        dw[5] |= uint32_t(detail::u(BarrierID, 0, 3));
        dw[5] |= uint32_t(detail::u(BarrierReturnByte, 8, 15));
        dw[5] |= uint32_t(detail::u(BarrierReturnGRFOffset, 24, 31));
    }
};

// register INSTPM (gen60.xml)
struct INSTPM {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kNum = 0x20c0;
    bool _3DStateInstructionDisable = false;
    bool _3DRenderingInstructionDisable = false;
    bool MediaInstructionDisable = false;
    bool CONSTANT_BUFFERAddressOffsetDisable = false;
    bool _3DStateInstructionDisableMask = false;
    bool _3DRenderingInstructionDisableMask = false;
    bool MediaInstructionDisableMask = false;
    bool CONSTANT_BUFFERAddressOffsetDisableMask = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(_3DStateInstructionDisable, 1, 1));
        dw[0] |= uint32_t(detail::u(_3DRenderingInstructionDisable, 2, 2));
        dw[0] |= uint32_t(detail::u(MediaInstructionDisable, 3, 3));
        dw[0] |= uint32_t(detail::u(CONSTANT_BUFFERAddressOffsetDisable, 6, 6));
        dw[0] |= uint32_t(detail::u(_3DStateInstructionDisableMask, 17, 17));
        dw[0] |= uint32_t(detail::u(_3DRenderingInstructionDisableMask, 18, 18));
        dw[0] |= uint32_t(detail::u(MediaInstructionDisableMask, 19, 19));
        dw[0] |= uint32_t(detail::u(CONSTANT_BUFFERAddressOffsetDisableMask, 22, 22));
    }
};

// struct DEPTH_STENCIL_STATE (gen60.xml)
struct DEPTH_STENCIL_STATE {
    static constexpr uint32_t kLength = 3;
    uint32_t BackfaceStencilPassDepthPassOp = 0;
    uint32_t BackfaceStencilPassDepthFailOp = 0;
    uint32_t BackfaceStencilFailOp = 0;
    uint32_t BackfaceStencilTestFunction = 0;
    bool DoubleSidedStencilEnable = false;
    bool StencilBufferWriteEnable = false;
    uint32_t StencilPassDepthPassOp = 0;
    uint32_t StencilPassDepthFailOp = 0;
    uint32_t StencilFailOp = 0;
    uint32_t StencilTestFunction = 0;
    bool StencilTestEnable = false;
    uint32_t BackfaceStencilWriteMask = 0;
    uint32_t BackfaceStencilTestMask = 0;
    uint32_t StencilWriteMask = 0;
    uint32_t StencilTestMask = 0;
    bool DepthBufferWriteEnable = false;
    uint32_t DepthTestFunction = 0;
    bool DepthTestEnable = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(BackfaceStencilPassDepthPassOp, 3, 5));
        dw[0] |= uint32_t(detail::u(BackfaceStencilPassDepthFailOp, 6, 8));
        dw[0] |= uint32_t(detail::u(BackfaceStencilFailOp, 9, 11));
        dw[0] |= uint32_t(detail::u(BackfaceStencilTestFunction, 12, 14));
        dw[0] |= uint32_t(detail::u(DoubleSidedStencilEnable, 15, 15));
        dw[0] |= uint32_t(detail::u(StencilBufferWriteEnable, 18, 18));
        dw[0] |= uint32_t(detail::u(StencilPassDepthPassOp, 19, 21));
        dw[0] |= uint32_t(detail::u(StencilPassDepthFailOp, 22, 24));
        dw[0] |= uint32_t(detail::u(StencilFailOp, 25, 27));
        dw[0] |= uint32_t(detail::u(StencilTestFunction, 28, 30));
        dw[0] |= uint32_t(detail::u(StencilTestEnable, 31, 31));
        dw[1] |= uint32_t(detail::u(BackfaceStencilWriteMask, 0, 7));
        dw[1] |= uint32_t(detail::u(BackfaceStencilTestMask, 8, 15));
        dw[1] |= uint32_t(detail::u(StencilWriteMask, 16, 23));
        dw[1] |= uint32_t(detail::u(StencilTestMask, 24, 31));
        dw[2] |= uint32_t(detail::u(DepthBufferWriteEnable, 26, 26));
        dw[2] |= uint32_t(detail::u(DepthTestFunction, 27, 29));
        dw[2] |= uint32_t(detail::u(DepthTestEnable, 31, 31));
    }
};

// instruction 3DSTATE_URB (gen60.xml)
struct T3DSTATE_URB {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 1;
    uint32_t _3DCommandSubOpcode = 5;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t VSNumberofURBEntries = 0;
    uint32_t VSURBEntryAllocationSize = 0;
    uint32_t GSURBEntryAllocationSize = 0;
    uint32_t GSNumberofURBEntries = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(VSNumberofURBEntries, 0, 15));
        dw[1] |= uint32_t(detail::u(VSURBEntryAllocationSize, 16, 23));
        dw[2] |= uint32_t(detail::u(GSURBEntryAllocationSize, 0, 2));
        dw[2] |= uint32_t(detail::u(GSNumberofURBEntries, 8, 17));
    }
};

// instruction 3DSTATE_BINDING_TABLE_POINTERS (gen60.xml)
struct T3DSTATE_BINDING_TABLE_POINTERS {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 2;
    bool VSBindingTableChange = false;
    bool GSBindingTableChange = false;
    bool PSBindingTableChange = false;
    uint32_t _3DCommandSubOpcode = 1;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t PointertoVSBindingTable = 0;
    uint64_t PointertoGSBindingTable = 0;
    uint64_t PointertoPSBindingTable = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(VSBindingTableChange, 8, 8));
        dw[0] |= uint32_t(detail::u(GSBindingTableChange, 9, 9));
        dw[0] |= uint32_t(detail::u(PSBindingTableChange, 12, 12));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(PointertoVSBindingTable, 5, 31));
        dw[2] |= uint32_t(detail::a(PointertoGSBindingTable, 5, 31));
        dw[3] |= uint32_t(detail::a(PointertoPSBindingTable, 5, 31));
    }
};

// instruction 3DSTATE_SAMPLER_STATE_POINTERS (gen60.xml)
struct T3DSTATE_SAMPLER_STATE_POINTERS {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 2;
    uint32_t VSSamplerStateChange = 0;
    uint32_t GSSamplerStateChange = 0;
    uint32_t PSSamplerStateChange = 0;
    uint32_t _3DCommandSubOpcode = 2;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t PointertoVSSamplerState = 0;
    uint64_t PointertoGSSamplerState = 0;
    uint64_t PointertoPSSamplerState = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(VSSamplerStateChange, 8, 8));
        dw[0] |= uint32_t(detail::u(GSSamplerStateChange, 9, 9));
        dw[0] |= uint32_t(detail::u(PSSamplerStateChange, 12, 12));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(PointertoVSSamplerState, 5, 31));
        dw[2] |= uint32_t(detail::a(PointertoGSSamplerState, 5, 31));
        dw[3] |= uint32_t(detail::a(PointertoPSSamplerState, 5, 31));
    }
};

// instruction 3DSTATE_VIEWPORT_STATE_POINTERS (gen60.xml)
struct T3DSTATE_VIEWPORT_STATE_POINTERS {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 2;
    uint32_t CLIPViewportStateChange = 0;
    uint32_t SFViewportStateChange = 0;
    uint32_t CCViewportStateChange = 0;
    uint32_t _3DCommandSubOpcode = 13;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t PointertoCLIP_VIEWPORT = 0;
    uint64_t PointertoSF_VIEWPORT = 0;
    uint64_t PointertoCC_VIEWPORT = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(CLIPViewportStateChange, 10, 10));
        dw[0] |= uint32_t(detail::u(SFViewportStateChange, 11, 11));
        dw[0] |= uint32_t(detail::u(CCViewportStateChange, 12, 12));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(PointertoCLIP_VIEWPORT, 5, 31));
        dw[2] |= uint32_t(detail::a(PointertoSF_VIEWPORT, 5, 31));
        dw[3] |= uint32_t(detail::a(PointertoCC_VIEWPORT, 5, 31));
    }
};

// instruction 3DSTATE_GS_SVB_INDEX (gen60.xml)
struct T3DSTATE_GS_SVB_INDEX {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 2;
    uint32_t _3DCommandSubOpcode = 11;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t LoadInternalVertexCount = 0;
    uint32_t IndexNumber = 0;
    uint32_t StreamedVertexBufferIndex = 0;
    uint32_t MaximumIndex = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(LoadInternalVertexCount, 0, 0));
        dw[1] |= uint32_t(detail::u(IndexNumber, 29, 30));
        dw[2] |= uint32_t(detail::u(StreamedVertexBufferIndex, 0, 31));
        dw[3] |= uint32_t(detail::u(MaximumIndex, 0, 31));
    }
};

// struct SF_VIEWPORT (gen60.xml)
struct SF_VIEWPORT {
    static constexpr uint32_t kLength = 8;
    static constexpr uint32_t ExcludesDWord01 = 0;
    float ViewportMatrixElementm00 = 0.0f;
    float ViewportMatrixElementm11 = 0.0f;
    float ViewportMatrixElementm22 = 0.0f;
    float ViewportMatrixElementm30 = 0.0f;
    float ViewportMatrixElementm31 = 0.0f;
    float ViewportMatrixElementm32 = 0.0f;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::f(ViewportMatrixElementm00, 0));
        dw[1] |= uint32_t(detail::f(ViewportMatrixElementm11, 0));
        dw[2] |= uint32_t(detail::f(ViewportMatrixElementm22, 0));
        dw[3] |= uint32_t(detail::f(ViewportMatrixElementm30, 0));
        dw[4] |= uint32_t(detail::f(ViewportMatrixElementm31, 0));
        dw[5] |= uint32_t(detail::f(ViewportMatrixElementm32, 0));
    }
};

// struct CLIP_VIEWPORT (gen40.xml)
struct CLIP_VIEWPORT {
    static constexpr uint32_t kLength = 4;
    float XMinClipGuardband = 0.0f;
    float XMaxClipGuardband = 0.0f;
    float YMinClipGuardband = 0.0f;
    float YMaxClipGuardband = 0.0f;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::f(XMinClipGuardband, 0));
        dw[1] |= uint32_t(detail::f(XMaxClipGuardband, 0));
        dw[2] |= uint32_t(detail::f(YMinClipGuardband, 0));
        dw[3] |= uint32_t(detail::f(YMaxClipGuardband, 0));
    }
};

// instruction MEDIA_GATEWAY_STATE (gen60.xml)
struct MEDIA_GATEWAY_STATE {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t SubOpcode = 3;
    uint32_t MediaCommandOpcode = 0;
    uint32_t Pipeline = 2;
    uint32_t CommandType = 3;
    uint32_t BarrierThreadCount = 0;
    uint32_t BarrierByte = 0;
    uint32_t BarrierID = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 15));
        dw[0] |= uint32_t(detail::u(SubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(MediaCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(Pipeline, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(BarrierThreadCount, 0, 7));
        dw[1] |= uint32_t(detail::u(BarrierByte, 8, 15));
        dw[1] |= uint32_t(detail::u(BarrierID, 16, 23));
    }
};

// instruction MEDIA_OBJECT (gen60.xml)
struct MEDIA_OBJECT {
    static constexpr uint32_t kLength = 6;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t Notusingscoreboard = 0;
    static constexpr uint32_t Usingscoreboard = 1;
    static constexpr uint32_t Nothreadsynchronization = 0;
    static constexpr uint32_t Threaddispatchissynchronizedbythespawnrootthreadmessage = 1;
    uint32_t DWordLength = 4;
    uint32_t MediaCommandSubOpcode = 0;
    uint32_t MediaCommandOpcode = 1;
    uint32_t MediaCommandPipeline = 2;
    uint32_t CommandType = 3;
    uint32_t InterfaceDescriptorOffset = 0;
    uint32_t IndirectDataLength = 0;
    uint32_t UseScoreboard = 0;
    uint32_t ThreadSynchronization = 0;
    bool ChildrenPresent = false;
    uint64_t IndirectDataStartAddress = 0;
    uint32_t ScoreboardX = 0;
    uint32_t ScoredboardY = 0;
    uint32_t ScoreboardMask = 0;
    uint32_t ScoreboardColor = 0;
    // variable length: 32-bit elements from dword 6 bit 0, appended by the caller:
    //   Inline Data (bits 0..31, uint)
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 15));
        dw[0] |= uint32_t(detail::u(MediaCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(MediaCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(MediaCommandPipeline, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(InterfaceDescriptorOffset, 0, 4));
        dw[2] |= uint32_t(detail::u(IndirectDataLength, 0, 16));
        dw[2] |= uint32_t(detail::u(UseScoreboard, 21, 21));
        dw[2] |= uint32_t(detail::u(ThreadSynchronization, 24, 24));
        dw[2] |= uint32_t(detail::u(ChildrenPresent, 31, 31));
        dw[3] |= uint32_t(detail::a(IndirectDataStartAddress, 0, 31));
        dw[4] |= uint32_t(detail::u(ScoreboardX, 0, 8));
        dw[4] |= uint32_t(detail::u(ScoredboardY, 16, 24));
        dw[5] |= uint32_t(detail::u(ScoreboardMask, 0, 7));
        dw[5] |= uint32_t(detail::u(ScoreboardColor, 16, 19));
    }
};

} // namespace fb::gen6::gx60
