// Intel Gen12 (DG1) command and state packers (generated from Mesa genxml)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Source: Mesa src/intel/genxml (git ce19b2e1875bd70e1f2c335d3806ca71200609c2), gen120.xml (TGL, gen 12) with imports:
//   gen120.xml
//   gen110.xml
//   gen90.xml
//   gen80.xml
//   gen75.xml
//   gen70.xml
//   gen60.xml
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

namespace fb::xe::gx {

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
inline constexpr uint32_t _3DPRIM_PATCHLIST_1 = 32;
inline constexpr uint32_t _3DPRIM_PATCHLIST_2 = 33;
inline constexpr uint32_t _3DPRIM_PATCHLIST_3 = 34;
inline constexpr uint32_t _3DPRIM_PATCHLIST_4 = 35;
inline constexpr uint32_t _3DPRIM_PATCHLIST_5 = 36;
inline constexpr uint32_t _3DPRIM_PATCHLIST_6 = 37;
inline constexpr uint32_t _3DPRIM_PATCHLIST_7 = 38;
inline constexpr uint32_t _3DPRIM_PATCHLIST_8 = 39;
inline constexpr uint32_t _3DPRIM_PATCHLIST_9 = 40;
inline constexpr uint32_t _3DPRIM_PATCHLIST_10 = 41;
inline constexpr uint32_t _3DPRIM_PATCHLIST_11 = 42;
inline constexpr uint32_t _3DPRIM_PATCHLIST_12 = 43;
inline constexpr uint32_t _3DPRIM_PATCHLIST_13 = 44;
inline constexpr uint32_t _3DPRIM_PATCHLIST_14 = 45;
inline constexpr uint32_t _3DPRIM_PATCHLIST_15 = 46;
inline constexpr uint32_t _3DPRIM_PATCHLIST_16 = 47;
inline constexpr uint32_t _3DPRIM_PATCHLIST_17 = 48;
inline constexpr uint32_t _3DPRIM_PATCHLIST_18 = 49;
inline constexpr uint32_t _3DPRIM_PATCHLIST_19 = 50;
inline constexpr uint32_t _3DPRIM_PATCHLIST_20 = 51;
inline constexpr uint32_t _3DPRIM_PATCHLIST_21 = 52;
inline constexpr uint32_t _3DPRIM_PATCHLIST_22 = 53;
inline constexpr uint32_t _3DPRIM_PATCHLIST_23 = 54;
inline constexpr uint32_t _3DPRIM_PATCHLIST_24 = 55;
inline constexpr uint32_t _3DPRIM_PATCHLIST_25 = 56;
inline constexpr uint32_t _3DPRIM_PATCHLIST_26 = 57;
inline constexpr uint32_t _3DPRIM_PATCHLIST_27 = 58;
inline constexpr uint32_t _3DPRIM_PATCHLIST_28 = 59;
inline constexpr uint32_t _3DPRIM_PATCHLIST_29 = 60;
inline constexpr uint32_t _3DPRIM_PATCHLIST_30 = 61;
inline constexpr uint32_t _3DPRIM_PATCHLIST_31 = 62;
inline constexpr uint32_t _3DPRIM_PATCHLIST_32 = 63;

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
inline constexpr uint32_t VFCOMP_STORE_PID = 7;

// enum Shader Channel Select
inline constexpr uint32_t SCS_ZERO = 0;
inline constexpr uint32_t SCS_ONE = 1;
inline constexpr uint32_t SCS_RED = 4;
inline constexpr uint32_t SCS_GREEN = 5;
inline constexpr uint32_t SCS_BLUE = 6;
inline constexpr uint32_t SCS_ALPHA = 7;

// enum Texture Coordinate Mode
inline constexpr uint32_t TCM_WRAP = 0;
inline constexpr uint32_t TCM_MIRROR = 1;
inline constexpr uint32_t TCM_CLAMP = 2;
inline constexpr uint32_t TCM_CUBE = 3;
inline constexpr uint32_t TCM_CLAMP_BORDER = 4;
inline constexpr uint32_t TCM_MIRROR_ONCE = 5;
inline constexpr uint32_t TCM_HALF_BORDER = 6;
inline constexpr uint32_t TCM_MIRROR_101 = 7;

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

// instruction MI_BATCH_BUFFER_START (gen110.xml)
struct MI_BATCH_BUFFER_START {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t ASI_GGTT = 0;
    static constexpr uint32_t ASI_PPGTT = 1;
    static constexpr uint32_t Firstlevelbatch = 0;
    static constexpr uint32_t Secondlevelbatch = 1;
    uint32_t DWordLength = 1;
    uint32_t AddressSpaceIndicator = 0;
    bool ResourceStreamerEnable = false;
    bool PredicationEnable = false;
    uint32_t SecondLevelBatchBuffer = 0;
    uint32_t MICommandOpcode = 49;
    uint32_t CommandType = 0;
    uint64_t BatchBufferStartAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(AddressSpaceIndicator, 8, 8));
        dw[0] |= uint32_t(detail::u(ResourceStreamerEnable, 10, 10));
        dw[0] |= uint32_t(detail::u(PredicationEnable, 15, 15));
        dw[0] |= uint32_t(detail::u(SecondLevelBatchBuffer, 22, 22));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        detail::put2(dw + 1, detail::a(BatchBufferStartAddress, 2, 63));
    }
};

// instruction MI_BATCH_BUFFER_END (gen110.xml)
struct MI_BATCH_BUFFER_END {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kBias = 1;
    bool EndContext = false;
    uint32_t MICommandOpcode = 10;
    uint32_t CommandType = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(EndContext, 0, 0));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction MI_LOAD_REGISTER_IMM (gen110.xml)
struct MI_LOAD_REGISTER_IMM {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 1;
    uint32_t ByteWriteDisables = 0;
    uint32_t AddCSMMIOStartOffset = 0;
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
        dw[0] |= uint32_t(detail::u(AddCSMMIOStartOffset, 19, 19));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(RegisterOffset, 2, 22));
        dw[2] |= uint32_t(detail::u(DataDWord, 0, 31));
    }
};

// instruction MI_STORE_DATA_IMM (gen120.xml)
struct MI_STORE_DATA_IMM {
    static constexpr uint32_t kLength = 4;
    // fields extend beyond kLength: pack(dw, n) writes n (kLength..kMaxLength) dwords, the
    // parts beyond n are dropped; set DWordLength = n - kBias
    static constexpr uint32_t kMaxLength = 5;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 2;
    bool ForceWriteCompletionCheck = false;
    uint32_t StoreQword = 0;
    bool UseGlobalGTT = false;
    uint32_t MICommandOpcode = 32;
    uint32_t CommandType = 0;
    uint32_t CoreModeEnable = 0;
    uint64_t Address = 0;
    uint64_t ImmediateData = 0;
    void pack(uint32_t* dw, uint32_t n = kLength) const {
        for (uint32_t i = 0; i < n; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 9));
        dw[0] |= uint32_t(detail::u(ForceWriteCompletionCheck, 10, 10));
        dw[0] |= uint32_t(detail::u(StoreQword, 21, 21));
        dw[0] |= uint32_t(detail::u(UseGlobalGTT, 22, 22));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(CoreModeEnable, 0, 0));
        detail::put2(dw + 1, detail::a(Address, 2, 47));
        {
            const uint64_t v = detail::u(ImmediateData, 0, 63);
            dw[3] |= uint32_t(v);
            if (n > 4) dw[4] |= uint32_t(v >> 32);
        }
    }
};

// instruction MI_COPY_MEM_MEM (gen80.xml)
struct MI_COPY_MEM_MEM {
    static constexpr uint32_t kLength = 5;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 3;
    bool UseGlobalGTTDestination = false;
    bool UseGlobalGTTSource = false;
    uint32_t MICommandOpcode = 46;
    uint32_t CommandType = 0;
    uint64_t DestinationMemoryAddress = 0;
    uint64_t SourceMemoryAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(UseGlobalGTTDestination, 21, 21));
        dw[0] |= uint32_t(detail::u(UseGlobalGTTSource, 22, 22));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        detail::put2(dw + 1, detail::a(DestinationMemoryAddress, 2, 63));
        detail::put2(dw + 3, detail::a(SourceMemoryAddress, 2, 63));
    }
};

// instruction MI_STORE_REGISTER_MEM (gen110.xml)
struct MI_STORE_REGISTER_MEM {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 2;
    uint32_t AddCSMMIOStartOffset = 0;
    bool PredicateEnable = false;
    bool UseGlobalGTT = false;
    uint32_t MICommandOpcode = 36;
    uint32_t CommandType = 0;
    uint64_t RegisterAddress = 0;
    uint64_t MemoryAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(AddCSMMIOStartOffset, 19, 19));
        dw[0] |= uint32_t(detail::u(PredicateEnable, 21, 21));
        dw[0] |= uint32_t(detail::u(UseGlobalGTT, 22, 22));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(RegisterAddress, 2, 22));
        detail::put2(dw + 2, detail::a(MemoryAddress, 2, 63));
    }
};

// instruction MI_LOAD_REGISTER_MEM (gen110.xml)
struct MI_LOAD_REGISTER_MEM {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 2;
    uint32_t AddCSMMIOStartOffset = 0;
    uint32_t AddLoopVariable = 0;
    bool AsyncModeEnable = false;
    bool UseGlobalGTT = false;
    uint32_t MICommandOpcode = 41;
    uint32_t CommandType = 0;
    uint64_t RegisterAddress = 0;
    uint64_t MemoryAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(AddCSMMIOStartOffset, 19, 19));
        dw[0] |= uint32_t(detail::u(AddLoopVariable, 20, 20));
        dw[0] |= uint32_t(detail::u(AsyncModeEnable, 21, 21));
        dw[0] |= uint32_t(detail::u(UseGlobalGTT, 22, 22));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(RegisterAddress, 2, 22));
        detail::put2(dw + 2, detail::a(MemoryAddress, 2, 63));
    }
};

// instruction MI_LOAD_REGISTER_REG (gen110.xml)
struct MI_LOAD_REGISTER_REG {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 1;
    uint32_t AddCSMMIOStartOffsetSource = 0;
    uint32_t AddCSMMIOStartOffsetDestination = 0;
    uint32_t MICommandOpcode = 42;
    uint32_t CommandType = 0;
    uint64_t SourceRegisterAddress = 0;
    uint64_t DestinationRegisterAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(AddCSMMIOStartOffsetSource, 18, 18));
        dw[0] |= uint32_t(detail::u(AddCSMMIOStartOffsetDestination, 19, 19));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(SourceRegisterAddress, 2, 22));
        dw[2] |= uint32_t(detail::a(DestinationRegisterAddress, 2, 22));
    }
};

// struct MI_MATH_ALU_INSTRUCTION (gen75.xml)
struct MI_MATH_ALU_INSTRUCTION {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t MI_ALU_REG0 = 0;
    static constexpr uint32_t MI_ALU_REG1 = 1;
    static constexpr uint32_t MI_ALU_REG2 = 2;
    static constexpr uint32_t MI_ALU_REG3 = 3;
    static constexpr uint32_t MI_ALU_REG4 = 4;
    static constexpr uint32_t MI_ALU_REG5 = 5;
    static constexpr uint32_t MI_ALU_REG6 = 6;
    static constexpr uint32_t MI_ALU_REG7 = 7;
    static constexpr uint32_t MI_ALU_REG8 = 8;
    static constexpr uint32_t MI_ALU_REG9 = 9;
    static constexpr uint32_t MI_ALU_REG10 = 10;
    static constexpr uint32_t MI_ALU_REG11 = 11;
    static constexpr uint32_t MI_ALU_REG12 = 12;
    static constexpr uint32_t MI_ALU_REG13 = 13;
    static constexpr uint32_t MI_ALU_REG14 = 14;
    static constexpr uint32_t MI_ALU_REG15 = 15;
    static constexpr uint32_t MI_ALU_SRCA = 32;
    static constexpr uint32_t MI_ALU_SRCB = 33;
    static constexpr uint32_t MI_ALU_ACCU = 49;
    static constexpr uint32_t MI_ALU_ZF = 50;
    static constexpr uint32_t MI_ALU_CF = 51;
    static constexpr uint32_t MI_ALU_NOOP = 0;
    static constexpr uint32_t MI_ALU_LOAD = 128;
    static constexpr uint32_t MI_ALU_LOADINV = 1152;
    static constexpr uint32_t MI_ALU_LOAD0 = 129;
    static constexpr uint32_t MI_ALU_LOAD1 = 1153;
    static constexpr uint32_t MI_ALU_ADD = 256;
    static constexpr uint32_t MI_ALU_SUB = 257;
    static constexpr uint32_t MI_ALU_AND = 258;
    static constexpr uint32_t MI_ALU_OR = 259;
    static constexpr uint32_t MI_ALU_XOR = 260;
    static constexpr uint32_t MI_ALU_STORE = 384;
    static constexpr uint32_t MI_ALU_STOREINV = 1408;
    uint32_t Operand2 = 0;
    uint32_t Operand1 = 0;
    uint32_t ALUOpcode = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(Operand2, 0, 9));
        dw[0] |= uint32_t(detail::u(Operand1, 10, 19));
        dw[0] |= uint32_t(detail::u(ALUOpcode, 20, 31));
    }
};

// instruction MI_MATH (gen90.xml)
struct MI_MATH {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t MICommandOpcode = 26;
    uint32_t CommandType = 0;
    // variable length: 32-bit elements from dword 1 bit 0, appended by the caller:
    //   Instruction (bits 0..31, MI_MATH_ALU_INSTRUCTION)
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction MI_PREDICATE (gen70.xml)
struct MI_PREDICATE {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kBias = 1;
    static constexpr uint32_t COMPARE_TRUE = 0;
    static constexpr uint32_t COMPARE_FALSE = 1;
    static constexpr uint32_t COMPARE_SRCS_EQUAL = 2;
    static constexpr uint32_t COMPARE_DELTAS_EQUAL = 3;
    static constexpr uint32_t COMBINE_SET = 0;
    static constexpr uint32_t COMBINE_AND = 1;
    static constexpr uint32_t COMBINE_OR = 2;
    static constexpr uint32_t COMBINE_XOR = 3;
    static constexpr uint32_t LOAD_KEEP = 0;
    static constexpr uint32_t LOAD_LOAD = 2;
    static constexpr uint32_t LOAD_LOADINV = 3;
    uint32_t CompareOperation = 0;
    uint32_t CombineOperation = 0;
    uint32_t LoadOperation = 0;
    uint32_t MICommandOpcode = 12;
    uint32_t CommandType = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(CompareOperation, 0, 1));
        dw[0] |= uint32_t(detail::u(CombineOperation, 3, 4));
        dw[0] |= uint32_t(detail::u(LoadOperation, 6, 7));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction MI_FLUSH_DW (gen110.xml)
struct MI_FLUSH_DW {
    static constexpr uint32_t kLength = 5;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t NoWrite = 0;
    static constexpr uint32_t WriteImmediateData = 1;
    static constexpr uint32_t WriteTimestamp = 3;
    static constexpr uint32_t DAT_PPGTT = 0;
    static constexpr uint32_t DAT_GGTT = 1;
    uint32_t DWordLength = 3;
    bool VideoPipelineCacheInvalidate = false;
    bool NotifyEnable = false;
    bool FlushLLC = false;
    uint32_t PostSyncOperation = 0;
    bool TLBInvalidate = false;
    uint32_t StoreDataIndex = 0;
    uint32_t MICommandOpcode = 38;
    uint32_t CommandType = 0;
    uint32_t DestinationAddressType = 0;
    uint64_t Address = 0;
    uint64_t ImmediateData = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 5));
        dw[0] |= uint32_t(detail::u(VideoPipelineCacheInvalidate, 7, 7));
        dw[0] |= uint32_t(detail::u(NotifyEnable, 8, 8));
        dw[0] |= uint32_t(detail::u(FlushLLC, 9, 9));
        dw[0] |= uint32_t(detail::u(PostSyncOperation, 14, 15));
        dw[0] |= uint32_t(detail::u(TLBInvalidate, 18, 18));
        dw[0] |= uint32_t(detail::u(StoreDataIndex, 21, 21));
        dw[0] |= uint32_t(detail::u(MICommandOpcode, 23, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(DestinationAddressType, 2, 2));
        detail::put2(dw + 1, detail::a(Address, 3, 47));
        detail::put2(dw + 3, detail::u(ImmediateData, 0, 63));
    }
};

// instruction PIPE_CONTROL (gen120.xml)
struct PIPE_CONTROL {
    static constexpr uint32_t kLength = 6;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t NoWrite = 0;
    static constexpr uint32_t WriteImmediateData = 1;
    static constexpr uint32_t WritePSDepthCount = 2;
    static constexpr uint32_t WriteTimestamp = 3;
    static constexpr uint32_t NoLRIOperation = 0;
    static constexpr uint32_t MMIOWriteImmediateData = 1;
    static constexpr uint32_t DAT_PPGTT = 0;
    static constexpr uint32_t DAT_GGTT = 1;
    uint32_t DWordLength = 4;
    bool HDCPipelineFlushEnable = false;
    bool L3ReadOnlyCacheInvalidationEnable = false;
    uint32_t _3DCommandSubOpcode = 0;
    uint32_t _3DCommandOpcode = 2;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    bool DepthCacheFlushEnable = false;
    bool StallAtPixelScoreboard = false;
    bool StateCacheInvalidationEnable = false;
    bool ConstantCacheInvalidationEnable = false;
    bool VFCacheInvalidationEnable = false;
    bool DCFlushEnable = false;
    bool PipeControlFlushEnable = false;
    bool NotifyEnable = false;
    bool IndirectStatePointersDisable = false;
    bool TextureCacheInvalidationEnable = false;
    bool InstructionCacheInvalidateEnable = false;
    bool RenderTargetCacheFlushEnable = false;
    bool DepthStallEnable = false;
    uint32_t PostSyncOperation = 0;
    bool GenericMediaStateClear = false;
    bool PSDSyncEnable = false;
    bool TLBInvalidate = false;
    bool GlobalSnapshotCountReset = false;
    bool CommandStreamerStallEnable = false;
    uint32_t StoreDataIndex = 0;
    bool ProtectedMemoryEnable = false;
    uint32_t LRIPostSyncOperation = 0;
    uint32_t DestinationAddressType = 0;
    bool FlushLLC = false;
    bool ProtectedMemoryDisable = false;
    bool TileCacheFlushEnable = false;
    bool CommandCacheInvalidateEnable = false;
    bool L3FabricFlush = false;
    uint64_t Address = 0;
    uint64_t ImmediateData = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(HDCPipelineFlushEnable, 9, 9));
        dw[0] |= uint32_t(detail::u(L3ReadOnlyCacheInvalidationEnable, 10, 10));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(DepthCacheFlushEnable, 0, 0));
        dw[1] |= uint32_t(detail::u(StallAtPixelScoreboard, 1, 1));
        dw[1] |= uint32_t(detail::u(StateCacheInvalidationEnable, 2, 2));
        dw[1] |= uint32_t(detail::u(ConstantCacheInvalidationEnable, 3, 3));
        dw[1] |= uint32_t(detail::u(VFCacheInvalidationEnable, 4, 4));
        dw[1] |= uint32_t(detail::u(DCFlushEnable, 5, 5));
        dw[1] |= uint32_t(detail::u(PipeControlFlushEnable, 7, 7));
        dw[1] |= uint32_t(detail::u(NotifyEnable, 8, 8));
        dw[1] |= uint32_t(detail::u(IndirectStatePointersDisable, 9, 9));
        dw[1] |= uint32_t(detail::u(TextureCacheInvalidationEnable, 10, 10));
        dw[1] |= uint32_t(detail::u(InstructionCacheInvalidateEnable, 11, 11));
        dw[1] |= uint32_t(detail::u(RenderTargetCacheFlushEnable, 12, 12));
        dw[1] |= uint32_t(detail::u(DepthStallEnable, 13, 13));
        dw[1] |= uint32_t(detail::u(PostSyncOperation, 14, 15));
        dw[1] |= uint32_t(detail::u(GenericMediaStateClear, 16, 16));
        dw[1] |= uint32_t(detail::u(PSDSyncEnable, 17, 17));
        dw[1] |= uint32_t(detail::u(TLBInvalidate, 18, 18));
        dw[1] |= uint32_t(detail::u(GlobalSnapshotCountReset, 19, 19));
        dw[1] |= uint32_t(detail::u(CommandStreamerStallEnable, 20, 20));
        dw[1] |= uint32_t(detail::u(StoreDataIndex, 21, 21));
        dw[1] |= uint32_t(detail::u(ProtectedMemoryEnable, 22, 22));
        dw[1] |= uint32_t(detail::u(LRIPostSyncOperation, 23, 23));
        dw[1] |= uint32_t(detail::u(DestinationAddressType, 24, 24));
        dw[1] |= uint32_t(detail::u(FlushLLC, 26, 26));
        dw[1] |= uint32_t(detail::u(ProtectedMemoryDisable, 27, 27));
        dw[1] |= uint32_t(detail::u(TileCacheFlushEnable, 28, 28));
        dw[1] |= uint32_t(detail::u(CommandCacheInvalidateEnable, 29, 29));
        dw[1] |= uint32_t(detail::u(L3FabricFlush, 30, 30));
        detail::put2(dw + 2, detail::a(Address, 2, 47));
        detail::put2(dw + 4, detail::u(ImmediateData, 0, 63));
    }
};

// instruction PIPELINE_SELECT (gen90.xml)
struct PIPELINE_SELECT {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kBias = 1;
    static constexpr uint32_t _3D = 0;
    static constexpr uint32_t Media = 1;
    static constexpr uint32_t GPGPU = 2;
    uint32_t PipelineSelection = 0;
    bool MediaSamplerDOPClockGateEnable = false;
    bool ForceMediaAwake = false;
    uint32_t MaskBits = 0;
    uint32_t _3DCommandSubOpcode = 4;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 1;
    uint32_t CommandType = 3;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(PipelineSelection, 0, 1));
        dw[0] |= uint32_t(detail::u(MediaSamplerDOPClockGateEnable, 4, 4));
        dw[0] |= uint32_t(detail::u(ForceMediaAwake, 5, 5));
        dw[0] |= uint32_t(detail::u(MaskBits, 8, 15));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction STATE_BASE_ADDRESS (gen110.xml)
struct STATE_BASE_ADDRESS {
    static constexpr uint32_t kLength = 22;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 20;
    uint32_t _3DCommandSubOpcode = 1;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 0;
    uint32_t CommandType = 3;
    bool GeneralStateBaseAddressModifyEnable = false;
    uint32_t GeneralStateMOCS = 0;
    uint64_t GeneralStateBaseAddress = 0;
    uint32_t StatelessDataPortAccessMOCS = 0;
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
    bool GeneralStateBufferSizeModifyEnable = false;
    uint32_t GeneralStateBufferSize = 0;
    bool DynamicStateBufferSizeModifyEnable = false;
    uint32_t DynamicStateBufferSize = 0;
    bool IndirectObjectBufferSizeModifyEnable = false;
    uint32_t IndirectObjectBufferSize = 0;
    bool InstructionBuffersizeModifyEnable = false;
    uint32_t InstructionBufferSize = 0;
    bool BindlessSurfaceStateBaseAddressModifyEnable = false;
    uint32_t BindlessSurfaceStateMOCS = 0;
    uint64_t BindlessSurfaceStateBaseAddress = 0;
    uint32_t BindlessSurfaceStateSize = 0;
    bool BindlessSamplerStateBaseAddressModifyEnable = false;
    uint32_t BindlessSamplerStateMOCS = 0;
    uint64_t BindlessSamplerStateBaseAddress = 0;
    uint32_t BindlessSamplerStateBufferSize = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(GeneralStateBaseAddressModifyEnable, 0, 0));
        dw[1] |= uint32_t(detail::u(GeneralStateMOCS, 4, 10));
        detail::put2(dw + 1, detail::a(GeneralStateBaseAddress, 12, 63));
        dw[3] |= uint32_t(detail::u(StatelessDataPortAccessMOCS, 16, 22));
        dw[4] |= uint32_t(detail::u(SurfaceStateBaseAddressModifyEnable, 0, 0));
        dw[4] |= uint32_t(detail::u(SurfaceStateMOCS, 4, 10));
        detail::put2(dw + 4, detail::a(SurfaceStateBaseAddress, 12, 63));
        dw[6] |= uint32_t(detail::u(DynamicStateBaseAddressModifyEnable, 0, 0));
        dw[6] |= uint32_t(detail::u(DynamicStateMOCS, 4, 10));
        detail::put2(dw + 6, detail::a(DynamicStateBaseAddress, 12, 63));
        dw[8] |= uint32_t(detail::u(IndirectObjectBaseAddressModifyEnable, 0, 0));
        dw[8] |= uint32_t(detail::u(IndirectObjectMOCS, 4, 10));
        detail::put2(dw + 8, detail::a(IndirectObjectBaseAddress, 12, 63));
        dw[10] |= uint32_t(detail::u(InstructionBaseAddressModifyEnable, 0, 0));
        dw[10] |= uint32_t(detail::u(InstructionMOCS, 4, 10));
        detail::put2(dw + 10, detail::a(InstructionBaseAddress, 12, 63));
        dw[12] |= uint32_t(detail::u(GeneralStateBufferSizeModifyEnable, 0, 0));
        dw[12] |= uint32_t(detail::u(GeneralStateBufferSize, 12, 31));
        dw[13] |= uint32_t(detail::u(DynamicStateBufferSizeModifyEnable, 0, 0));
        dw[13] |= uint32_t(detail::u(DynamicStateBufferSize, 12, 31));
        dw[14] |= uint32_t(detail::u(IndirectObjectBufferSizeModifyEnable, 0, 0));
        dw[14] |= uint32_t(detail::u(IndirectObjectBufferSize, 12, 31));
        dw[15] |= uint32_t(detail::u(InstructionBuffersizeModifyEnable, 0, 0));
        dw[15] |= uint32_t(detail::u(InstructionBufferSize, 12, 31));
        dw[16] |= uint32_t(detail::u(BindlessSurfaceStateBaseAddressModifyEnable, 0, 0));
        dw[16] |= uint32_t(detail::u(BindlessSurfaceStateMOCS, 4, 10));
        detail::put2(dw + 16, detail::a(BindlessSurfaceStateBaseAddress, 12, 63));
        dw[18] |= uint32_t(detail::u(BindlessSurfaceStateSize, 12, 31));
        dw[19] |= uint32_t(detail::u(BindlessSamplerStateBaseAddressModifyEnable, 0, 0));
        dw[19] |= uint32_t(detail::u(BindlessSamplerStateMOCS, 4, 10));
        detail::put2(dw + 19, detail::a(BindlessSamplerStateBaseAddress, 12, 63));
        dw[21] |= uint32_t(detail::u(BindlessSamplerStateBufferSize, 12, 31));
    }
};

// instruction STATE_SIP (gen80.xml)
struct STATE_SIP {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 1;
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
        detail::put2(dw + 1, detail::a(SystemInstructionPointer, 4, 63));
    }
};

// instruction 3DSTATE_BINDING_TABLE_POOL_ALLOC (gen80.xml)
struct T3DSTATE_BINDING_TABLE_POOL_ALLOC {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t NoValidData = 0;
    uint32_t DWordLength = 2;
    uint32_t _3DCommandSubOpcode = 25;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t MOCS = 0;
    bool BindingTablePoolEnable = false;
    uint64_t BindingTablePoolBaseAddress = 0;
    uint32_t BindingTablePoolBufferSize = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(MOCS, 0, 6));
        dw[1] |= uint32_t(detail::u(BindingTablePoolEnable, 11, 11));
        detail::put2(dw + 1, detail::a(BindingTablePoolBaseAddress, 12, 63));
        dw[3] |= uint32_t(detail::u(BindingTablePoolBufferSize, 12, 31));
    }
};

// instruction 3DSTATE_VF (gen110.xml)
struct T3DSTATE_VF {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    bool IndexedDrawCutIndexEnable = false;
    bool ComponentPackingEnable = false;
    bool SequentialDrawCutIndexEnable = false;
    bool VertexIDOffsetEnable = false;
    uint32_t _3DCommandSubOpcode = 12;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t CutIndex = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(IndexedDrawCutIndexEnable, 8, 8));
        dw[0] |= uint32_t(detail::u(ComponentPackingEnable, 9, 9));
        dw[0] |= uint32_t(detail::u(SequentialDrawCutIndexEnable, 10, 10));
        dw[0] |= uint32_t(detail::u(VertexIDOffsetEnable, 11, 11));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(CutIndex, 0, 31));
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

// instruction 3DSTATE_VF_TOPOLOGY (gen80.xml)
struct T3DSTATE_VF_TOPOLOGY {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 75;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t PrimitiveTopologyType = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(PrimitiveTopologyType, 0, 5));
    }
};

// instruction 3DSTATE_VF_INSTANCING (gen80.xml)
struct T3DSTATE_VF_INSTANCING {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 1;
    uint32_t _3DCommandSubOpcode = 73;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t VertexElementIndex = 0;
    bool InstancingEnable = false;
    uint32_t InstanceDataStepRate = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(VertexElementIndex, 0, 5));
        dw[1] |= uint32_t(detail::u(InstancingEnable, 8, 8));
        dw[2] |= uint32_t(detail::u(InstanceDataStepRate, 0, 31));
    }
};

// instruction 3DSTATE_VF_SGVS (gen80.xml)
struct T3DSTATE_VF_SGVS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t COMP_0 = 0;
    static constexpr uint32_t COMP_1 = 1;
    static constexpr uint32_t COMP_2 = 2;
    static constexpr uint32_t COMP_3 = 3;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 74;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t VertexIDElementOffset = 0;
    uint32_t VertexIDComponentNumber = 0;
    bool VertexIDEnable = false;
    uint32_t InstanceIDElementOffset = 0;
    uint32_t InstanceIDComponentNumber = 0;
    bool InstanceIDEnable = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(VertexIDElementOffset, 0, 5));
        dw[1] |= uint32_t(detail::u(VertexIDComponentNumber, 13, 14));
        dw[1] |= uint32_t(detail::u(VertexIDEnable, 15, 15));
        dw[1] |= uint32_t(detail::u(InstanceIDElementOffset, 16, 21));
        dw[1] |= uint32_t(detail::u(InstanceIDComponentNumber, 29, 30));
        dw[1] |= uint32_t(detail::u(InstanceIDEnable, 31, 31));
    }
};

// instruction 3DSTATE_VF_SGVS_2 (gen110.xml)
struct T3DSTATE_VF_SGVS_2 {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t VERTEX_LOCATION = 1;
    static constexpr uint32_t XP0_PARAMETER = 0;
    static constexpr uint32_t COMP_0 = 0;
    static constexpr uint32_t COMP_1 = 1;
    static constexpr uint32_t COMP_2 = 2;
    static constexpr uint32_t COMP_3 = 3;
    static constexpr uint32_t StartingInstanceLocation = 1;
    static constexpr uint32_t XP1_PARAMETER = 0;
    uint32_t DWordLength = 1;
    uint32_t _3DCommandSubOpcode = 86;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t XP0ElementOffset = 0;
    uint32_t XP0SourceSelect = 0;
    uint32_t XP0ComponentNumber = 0;
    bool XP0Enable = false;
    uint32_t XP1ElementOffset = 0;
    uint32_t XP1SourceSelect = 0;
    uint32_t XP1ComponentNumber = 0;
    bool XP1Enable = false;
    uint32_t XP2ElementOffset = 0;
    uint32_t XP2ComponentNumber = 0;
    bool XP2Enable = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(XP0ElementOffset, 0, 5));
        dw[1] |= uint32_t(detail::u(XP0SourceSelect, 12, 12));
        dw[1] |= uint32_t(detail::u(XP0ComponentNumber, 13, 14));
        dw[1] |= uint32_t(detail::u(XP0Enable, 15, 15));
        dw[1] |= uint32_t(detail::u(XP1ElementOffset, 16, 21));
        dw[1] |= uint32_t(detail::u(XP1SourceSelect, 28, 28));
        dw[1] |= uint32_t(detail::u(XP1ComponentNumber, 29, 30));
        dw[1] |= uint32_t(detail::u(XP1Enable, 31, 31));
        dw[2] |= uint32_t(detail::u(XP2ElementOffset, 0, 5));
        dw[2] |= uint32_t(detail::u(XP2ComponentNumber, 13, 14));
        dw[2] |= uint32_t(detail::u(XP2Enable, 15, 15));
    }
};

// struct VERTEX_BUFFER_STATE (gen120.xml)
struct VERTEX_BUFFER_STATE {
    static constexpr uint32_t kLength = 4;
    uint32_t BufferPitch = 0;
    bool NullVertexBuffer = false;
    bool AddressModifyEnable = false;
    uint32_t MOCS = 0;
    bool L3BypassDisable = false;
    uint32_t VertexBufferIndex = 0;
    uint64_t BufferStartingAddress = 0;
    uint32_t BufferSize = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(BufferPitch, 0, 11));
        dw[0] |= uint32_t(detail::u(NullVertexBuffer, 13, 13));
        dw[0] |= uint32_t(detail::u(AddressModifyEnable, 14, 14));
        dw[0] |= uint32_t(detail::u(MOCS, 16, 22));
        dw[0] |= uint32_t(detail::u(L3BypassDisable, 25, 25));
        dw[0] |= uint32_t(detail::u(VertexBufferIndex, 26, 31));
        detail::put2(dw + 1, detail::a(BufferStartingAddress, 0, 63));
        dw[3] |= uint32_t(detail::u(BufferSize, 0, 31));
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

// instruction 3DSTATE_INDEX_BUFFER (gen120.xml)
struct T3DSTATE_INDEX_BUFFER {
    static constexpr uint32_t kLength = 5;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t INDEX_BYTE = 0;
    static constexpr uint32_t INDEX_WORD = 1;
    static constexpr uint32_t INDEX_DWORD = 2;
    uint32_t DWordLength = 3;
    uint32_t _3DCommandSubOpcode = 10;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t MOCS = 0;
    uint32_t IndexFormat = 0;
    bool L3BypassDisable = false;
    uint64_t BufferStartingAddress = 0;
    uint32_t BufferSize = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(MOCS, 0, 6));
        dw[1] |= uint32_t(detail::u(IndexFormat, 8, 9));
        dw[1] |= uint32_t(detail::u(L3BypassDisable, 11, 11));
        detail::put2(dw + 2, detail::a(BufferStartingAddress, 0, 63));
        dw[4] |= uint32_t(detail::u(BufferSize, 0, 31));
    }
};

// instruction 3DSTATE_URB_VS (gen80.xml)
struct T3DSTATE_URB_VS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 48;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t VSNumberofURBEntries = 0;
    uint32_t VSURBEntryAllocationSize = 0;
    uint32_t VSURBStartingAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(VSNumberofURBEntries, 0, 15));
        dw[1] |= uint32_t(detail::u(VSURBEntryAllocationSize, 16, 24));
        dw[1] |= uint32_t(detail::u(VSURBStartingAddress, 25, 31));
    }
};

// instruction 3DSTATE_URB_HS (gen80.xml)
struct T3DSTATE_URB_HS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 49;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t HSNumberofURBEntries = 0;
    uint32_t HSURBEntryAllocationSize = 0;
    uint32_t HSURBStartingAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(HSNumberofURBEntries, 0, 15));
        dw[1] |= uint32_t(detail::u(HSURBEntryAllocationSize, 16, 24));
        dw[1] |= uint32_t(detail::u(HSURBStartingAddress, 25, 31));
    }
};

// instruction 3DSTATE_URB_DS (gen80.xml)
struct T3DSTATE_URB_DS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 50;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t DSNumberofURBEntries = 0;
    uint32_t DSURBEntryAllocationSize = 0;
    uint32_t DSURBStartingAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(DSNumberofURBEntries, 0, 15));
        dw[1] |= uint32_t(detail::u(DSURBEntryAllocationSize, 16, 24));
        dw[1] |= uint32_t(detail::u(DSURBStartingAddress, 25, 31));
    }
};

// instruction 3DSTATE_URB_GS (gen80.xml)
struct T3DSTATE_URB_GS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 51;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t GSNumberofURBEntries = 0;
    uint32_t GSURBEntryAllocationSize = 0;
    uint32_t GSURBStartingAddress = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(GSNumberofURBEntries, 0, 15));
        dw[1] |= uint32_t(detail::u(GSURBEntryAllocationSize, 16, 24));
        dw[1] |= uint32_t(detail::u(GSURBStartingAddress, 25, 31));
    }
};

// instruction 3DSTATE_PUSH_CONSTANT_ALLOC_VS (gen75.xml)
struct T3DSTATE_PUSH_CONSTANT_ALLOC_VS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 18;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t ConstantBufferSize = 0;
    uint32_t ConstantBufferOffset = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(ConstantBufferSize, 0, 5));
        dw[1] |= uint32_t(detail::u(ConstantBufferOffset, 16, 20));
    }
};

// instruction 3DSTATE_PUSH_CONSTANT_ALLOC_HS (gen75.xml)
struct T3DSTATE_PUSH_CONSTANT_ALLOC_HS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 19;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t ConstantBufferSize = 0;
    uint32_t ConstantBufferOffset = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(ConstantBufferSize, 0, 5));
        dw[1] |= uint32_t(detail::u(ConstantBufferOffset, 16, 20));
    }
};

// instruction 3DSTATE_PUSH_CONSTANT_ALLOC_DS (gen75.xml)
struct T3DSTATE_PUSH_CONSTANT_ALLOC_DS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 20;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t ConstantBufferSize = 0;
    uint32_t ConstantBufferOffset = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(ConstantBufferSize, 0, 5));
        dw[1] |= uint32_t(detail::u(ConstantBufferOffset, 16, 20));
    }
};

// instruction 3DSTATE_PUSH_CONSTANT_ALLOC_GS (gen75.xml)
struct T3DSTATE_PUSH_CONSTANT_ALLOC_GS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 21;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t ConstantBufferSize = 0;
    uint32_t ConstantBufferOffset = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(ConstantBufferSize, 0, 5));
        dw[1] |= uint32_t(detail::u(ConstantBufferOffset, 16, 20));
    }
};

// instruction 3DSTATE_PUSH_CONSTANT_ALLOC_PS (gen75.xml)
struct T3DSTATE_PUSH_CONSTANT_ALLOC_PS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 22;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t ConstantBufferSize = 0;
    uint32_t ConstantBufferOffset = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(ConstantBufferSize, 0, 5));
        dw[1] |= uint32_t(detail::u(ConstantBufferOffset, 16, 20));
    }
};

// instruction 3DSTATE_VS (gen110.xml)
struct T3DSTATE_VS {
    static constexpr uint32_t kLength = 9;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t IEEE754 = 0;
    static constexpr uint32_t Alternate = 1;
    static constexpr uint32_t High = 1;
    static constexpr uint32_t NoSamplers = 0;
    static constexpr uint32_t _14Samplers = 1;
    static constexpr uint32_t _58Samplers = 2;
    static constexpr uint32_t _912Samplers = 3;
    static constexpr uint32_t _1316Samplers = 4;
    uint32_t DWordLength = 7;
    uint32_t _3DCommandSubOpcode = 16;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t KernelStartPointer = 0;
    bool SoftwareExceptionEnable = false;
    bool AccessesUAV = false;
    bool IllegalOpcodeExceptionEnable = false;
    uint32_t FloatingPointMode = 0;
    uint32_t ThreadDispatchPriority = 0;
    uint32_t BindingTableEntryCount = 0;
    uint32_t SamplerCount = 0;
    bool VectorMaskEnable = false;
    uint32_t PerThreadScratchSpace = 0;
    uint64_t ScratchSpaceBasePointer = 0;
    uint32_t VertexURBEntryReadOffset = 0;
    uint32_t VertexURBEntryReadLength = 0;
    uint32_t DispatchGRFStartRegisterForURBData = 0;
    bool Enable = false;
    bool VertexCacheDisable = false;
    bool SIMD8DispatchEnable = false;
    bool SIMD8SingleInstanceDispatchEnable = false;
    bool StatisticsEnable = false;
    uint32_t MaximumNumberofThreads = 0;
    uint32_t UserClipDistanceCullTestEnableBitmask = 0;
    uint32_t UserClipDistanceClipTestEnableBitmask = 0;
    uint32_t VertexURBEntryOutputLength = 0;
    uint32_t VertexURBEntryOutputReadOffset = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        detail::put2(dw + 1, detail::a(KernelStartPointer, 6, 63));
        dw[3] |= uint32_t(detail::u(SoftwareExceptionEnable, 7, 7));
        dw[3] |= uint32_t(detail::u(AccessesUAV, 12, 12));
        dw[3] |= uint32_t(detail::u(IllegalOpcodeExceptionEnable, 13, 13));
        dw[3] |= uint32_t(detail::u(FloatingPointMode, 16, 16));
        dw[3] |= uint32_t(detail::u(ThreadDispatchPriority, 17, 17));
        dw[3] |= uint32_t(detail::u(BindingTableEntryCount, 18, 25));
        dw[3] |= uint32_t(detail::u(SamplerCount, 27, 29));
        dw[3] |= uint32_t(detail::u(VectorMaskEnable, 30, 30));
        dw[4] |= uint32_t(detail::u(PerThreadScratchSpace, 0, 3));
        detail::put2(dw + 4, detail::a(ScratchSpaceBasePointer, 10, 63));
        dw[6] |= uint32_t(detail::u(VertexURBEntryReadOffset, 4, 9));
        dw[6] |= uint32_t(detail::u(VertexURBEntryReadLength, 11, 16));
        dw[6] |= uint32_t(detail::u(DispatchGRFStartRegisterForURBData, 20, 24));
        dw[7] |= uint32_t(detail::u(Enable, 0, 0));
        dw[7] |= uint32_t(detail::u(VertexCacheDisable, 1, 1));
        dw[7] |= uint32_t(detail::u(SIMD8DispatchEnable, 2, 2));
        dw[7] |= uint32_t(detail::u(SIMD8SingleInstanceDispatchEnable, 9, 9));
        dw[7] |= uint32_t(detail::u(StatisticsEnable, 10, 10));
        dw[7] |= uint32_t(detail::u(MaximumNumberofThreads, 22, 31));
        dw[8] |= uint32_t(detail::u(UserClipDistanceCullTestEnableBitmask, 0, 7));
        dw[8] |= uint32_t(detail::u(UserClipDistanceClipTestEnableBitmask, 8, 15));
        dw[8] |= uint32_t(detail::u(VertexURBEntryOutputLength, 16, 20));
        dw[8] |= uint32_t(detail::u(VertexURBEntryOutputReadOffset, 21, 26));
    }
};

// instruction 3DSTATE_HS (gen120.xml)
struct T3DSTATE_HS {
    static constexpr uint32_t kLength = 9;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t IEEE754 = 0;
    static constexpr uint32_t alternate = 1;
    static constexpr uint32_t High = 1;
    static constexpr uint32_t NoSamplers = 0;
    static constexpr uint32_t _14Samplers = 1;
    static constexpr uint32_t _58Samplers = 2;
    static constexpr uint32_t _912Samplers = 3;
    static constexpr uint32_t _1316Samplers = 4;
    static constexpr uint32_t DISPATCH_MODE_SINGLE_PATCH = 0;
    static constexpr uint32_t DISPATCH_MODE_8_PATCH = 2;
    uint32_t DWordLength = 7;
    uint32_t _3DCommandSubOpcode = 27;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    bool SoftwareExceptionEnable = false;
    bool IllegalOpcodeExceptionEnable = false;
    uint32_t FloatingPointMode = 0;
    uint32_t ThreadDispatchPriority = 0;
    uint32_t BindingTableEntryCount = 0;
    uint32_t SamplerCount = 0;
    uint32_t InstanceCount = 0;
    uint32_t MaximumNumberofThreads = 0;
    bool StatisticsEnable = false;
    bool Enable = false;
    uint64_t KernelStartPointer = 0;
    uint32_t PerThreadScratchSpace = 0;
    uint64_t ScratchSpaceBasePointer = 0;
    bool IncludePrimitiveID = false;
    uint32_t PatchCountThreshold = 0;
    uint32_t VertexURBEntryReadOffset = 0;
    uint32_t VertexURBEntryReadLength = 0;
    uint32_t DispatchMode = 0;
    uint32_t DispatchGRFStartRegisterForURBData = 0;
    bool IncludeVertexHandles = false;
    bool AccessesUAV = false;
    bool VectorMaskEnable = false;
    bool SingleProgramFlow = false;
    uint32_t DispatchGRFStartRegisterForURBData5 = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(SoftwareExceptionEnable, 12, 12));
        dw[1] |= uint32_t(detail::u(IllegalOpcodeExceptionEnable, 13, 13));
        dw[1] |= uint32_t(detail::u(FloatingPointMode, 16, 16));
        dw[1] |= uint32_t(detail::u(ThreadDispatchPriority, 17, 17));
        dw[1] |= uint32_t(detail::u(BindingTableEntryCount, 18, 25));
        dw[1] |= uint32_t(detail::u(SamplerCount, 27, 29));
        dw[2] |= uint32_t(detail::u(InstanceCount, 0, 4));
        dw[2] |= uint32_t(detail::u(MaximumNumberofThreads, 8, 16));
        dw[2] |= uint32_t(detail::u(StatisticsEnable, 29, 29));
        dw[2] |= uint32_t(detail::u(Enable, 31, 31));
        detail::put2(dw + 3, detail::a(KernelStartPointer, 6, 63));
        dw[5] |= uint32_t(detail::u(PerThreadScratchSpace, 0, 3));
        detail::put2(dw + 5, detail::a(ScratchSpaceBasePointer, 10, 63));
        dw[7] |= uint32_t(detail::u(IncludePrimitiveID, 0, 0));
        dw[7] |= uint32_t(detail::u(PatchCountThreshold, 1, 3));
        dw[7] |= uint32_t(detail::u(VertexURBEntryReadOffset, 4, 9));
        dw[7] |= uint32_t(detail::u(VertexURBEntryReadLength, 11, 16));
        dw[7] |= uint32_t(detail::u(DispatchMode, 17, 18));
        dw[7] |= uint32_t(detail::u(DispatchGRFStartRegisterForURBData, 19, 23));
        dw[7] |= uint32_t(detail::u(IncludeVertexHandles, 24, 24));
        dw[7] |= uint32_t(detail::u(AccessesUAV, 25, 25));
        dw[7] |= uint32_t(detail::u(VectorMaskEnable, 26, 26));
        dw[7] |= uint32_t(detail::u(SingleProgramFlow, 27, 27));
        dw[7] |= uint32_t(detail::u(DispatchGRFStartRegisterForURBData5, 28, 28));
    }
};

// instruction 3DSTATE_TE (gen120.xml)
struct T3DSTATE_TE {
    static constexpr uint32_t kLength = 5;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t HW_TESS = 0;
    static constexpr uint32_t QUAD = 0;
    static constexpr uint32_t TRI = 1;
    static constexpr uint32_t ISOLINE = 2;
    static constexpr uint32_t OUTPUT_POINT = 0;
    static constexpr uint32_t OUTPUT_LINE = 1;
    static constexpr uint32_t OUTPUT_TRI_CW = 2;
    static constexpr uint32_t OUTPUT_TRI_CCW = 3;
    static constexpr uint32_t INTEGER = 0;
    static constexpr uint32_t ODD_FRACTIONAL = 1;
    static constexpr uint32_t EVEN_FRACTIONAL = 2;
    static constexpr uint32_t FLOAT32 = 0;
    static constexpr uint32_t FLOAT16 = 1;
    static constexpr uint32_t LEGACY = 0;
    static constexpr uint32_t REVERSED = 2;
    static constexpr uint32_t REVERSED_TRI_INSIDE_SEPARATE = 3;
    uint32_t DWordLength = 3;
    uint32_t _3DCommandSubOpcode = 28;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    bool TEEnable = false;
    uint32_t TEMode = 0;
    uint32_t TEDomain = 0;
    uint32_t OutputTopology = 0;
    uint32_t Partitioning = 0;
    bool TessellationScaleFactorEnable = false;
    uint32_t TessellationFactorFormat = 0;
    uint32_t PatchHeaderLayout = 0;
    float MaximumTessellationFactorOdd = 0.0f;
    float MaximumTessellationFactorNotOdd = 0.0f;
    float TessellationScaleFactor = 0.0f;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(TEEnable, 0, 0));
        dw[1] |= uint32_t(detail::u(TEMode, 1, 2));
        dw[1] |= uint32_t(detail::u(TEDomain, 4, 5));
        dw[1] |= uint32_t(detail::u(OutputTopology, 8, 9));
        dw[1] |= uint32_t(detail::u(Partitioning, 12, 13));
        dw[1] |= uint32_t(detail::u(TessellationScaleFactorEnable, 19, 19));
        dw[1] |= uint32_t(detail::u(TessellationFactorFormat, 20, 20));
        dw[1] |= uint32_t(detail::u(PatchHeaderLayout, 22, 23));
        dw[2] |= uint32_t(detail::f(MaximumTessellationFactorOdd, 0));
        dw[3] |= uint32_t(detail::f(MaximumTessellationFactorNotOdd, 0));
        dw[4] |= uint32_t(detail::f(TessellationScaleFactor, 0));
    }
};

// instruction 3DSTATE_DS (gen120.xml)
struct T3DSTATE_DS {
    static constexpr uint32_t kLength = 11;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t IEEE754 = 0;
    static constexpr uint32_t Alternate = 1;
    static constexpr uint32_t High = 1;
    static constexpr uint32_t NoSamplers = 0;
    static constexpr uint32_t _14Samplers = 1;
    static constexpr uint32_t _58Samplers = 2;
    static constexpr uint32_t _912Samplers = 3;
    static constexpr uint32_t _1316Samplers = 4;
    static constexpr uint32_t DISPATCH_MODE_SIMD8_SINGLE_PATCH = 1;
    static constexpr uint32_t DISPATCH_MODE_SIMD8_SINGLE_OR_DUAL_PATCH = 2;
    uint32_t DWordLength = 9;
    uint32_t _3DCommandSubOpcode = 29;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t KernelStartPointer = 0;
    bool SoftwareExceptionEnable = false;
    bool IllegalOpcodeExceptionEnable = false;
    bool AccessesUAV = false;
    uint32_t FloatingPointMode = 0;
    uint32_t ThreadDispatchPriority = 0;
    uint32_t BindingTableEntryCount = 0;
    uint32_t SamplerCount = 0;
    bool VectorMaskEnable = false;
    uint32_t PerThreadScratchSpace = 0;
    uint64_t ScratchSpaceBasePointer = 0;
    uint32_t PatchURBEntryReadOffset = 0;
    uint32_t PatchURBEntryReadLength = 0;
    uint32_t DispatchGRFStartRegisterForURBData = 0;
    bool Enable = false;
    bool CacheDisable = false;
    bool ComputeWCoordinateEnable = false;
    uint32_t DispatchMode = 0;
    bool PrimitiveIDNotRequired = false;
    bool StatisticsEnable = false;
    uint32_t MaximumNumberofThreads = 0;
    uint32_t UserClipDistanceCullTestEnableBitmask = 0;
    uint32_t UserClipDistanceClipTestEnableBitmask = 0;
    uint32_t VertexURBEntryOutputLength = 0;
    uint32_t VertexURBEntryOutputReadOffset = 0;
    uint64_t DUAL_PATCHKernelStartPointer = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        detail::put2(dw + 1, detail::a(KernelStartPointer, 6, 63));
        dw[3] |= uint32_t(detail::u(SoftwareExceptionEnable, 7, 7));
        dw[3] |= uint32_t(detail::u(IllegalOpcodeExceptionEnable, 13, 13));
        dw[3] |= uint32_t(detail::u(AccessesUAV, 14, 14));
        dw[3] |= uint32_t(detail::u(FloatingPointMode, 16, 16));
        dw[3] |= uint32_t(detail::u(ThreadDispatchPriority, 17, 17));
        dw[3] |= uint32_t(detail::u(BindingTableEntryCount, 18, 25));
        dw[3] |= uint32_t(detail::u(SamplerCount, 27, 29));
        dw[3] |= uint32_t(detail::u(VectorMaskEnable, 30, 30));
        dw[4] |= uint32_t(detail::u(PerThreadScratchSpace, 0, 3));
        detail::put2(dw + 4, detail::a(ScratchSpaceBasePointer, 10, 63));
        dw[6] |= uint32_t(detail::u(PatchURBEntryReadOffset, 4, 9));
        dw[6] |= uint32_t(detail::u(PatchURBEntryReadLength, 11, 17));
        dw[6] |= uint32_t(detail::u(DispatchGRFStartRegisterForURBData, 20, 24));
        dw[7] |= uint32_t(detail::u(Enable, 0, 0));
        dw[7] |= uint32_t(detail::u(CacheDisable, 1, 1));
        dw[7] |= uint32_t(detail::u(ComputeWCoordinateEnable, 2, 2));
        dw[7] |= uint32_t(detail::u(DispatchMode, 3, 4));
        dw[7] |= uint32_t(detail::u(PrimitiveIDNotRequired, 9, 9));
        dw[7] |= uint32_t(detail::u(StatisticsEnable, 10, 10));
        dw[7] |= uint32_t(detail::u(MaximumNumberofThreads, 21, 30));
        dw[8] |= uint32_t(detail::u(UserClipDistanceCullTestEnableBitmask, 0, 7));
        dw[8] |= uint32_t(detail::u(UserClipDistanceClipTestEnableBitmask, 8, 15));
        dw[8] |= uint32_t(detail::u(VertexURBEntryOutputLength, 16, 20));
        dw[8] |= uint32_t(detail::u(VertexURBEntryOutputReadOffset, 21, 26));
        detail::put2(dw + 9, detail::a(DUAL_PATCHKernelStartPointer, 6, 63));
    }
};

// instruction 3DSTATE_GS (gen110.xml)
struct T3DSTATE_GS {
    static constexpr uint32_t kLength = 10;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t IEEE754 = 0;
    static constexpr uint32_t Alternate = 1;
    static constexpr uint32_t High = 1;
    static constexpr uint32_t NoSamplers = 0;
    static constexpr uint32_t _14Samplers = 1;
    static constexpr uint32_t _58Samplers = 2;
    static constexpr uint32_t _912Samplers = 3;
    static constexpr uint32_t _1316Samplers = 4;
    static constexpr uint32_t LEADING = 0;
    static constexpr uint32_t TRAILING = 1;
    static constexpr uint32_t DISPATCH_MODE_SIMD8 = 3;
    static constexpr uint32_t CUT = 0;
    static constexpr uint32_t SID = 1;
    uint32_t DWordLength = 8;
    uint32_t _3DCommandSubOpcode = 17;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t KernelStartPointer = 0;
    uint32_t ExpectedVertexCount = 0;
    bool SoftwareExceptionEnable = false;
    bool MaskStackExceptionEnable = false;
    bool AccessesUAV = false;
    bool IllegalOpcodeExceptionEnable = false;
    uint32_t FloatingPointMode = 0;
    uint32_t ThreadDispatchPriority = 0;
    uint32_t BindingTableEntryCount = 0;
    uint32_t SamplerCount = 0;
    bool VectorMaskEnable = false;
    bool SingleProgramFlow = false;
    uint32_t PerThreadScratchSpace = 0;
    uint64_t ScratchSpaceBasePointer = 0;
    uint32_t DispatchGRFStartRegisterForURBData = 0;
    uint32_t VertexURBEntryReadOffset = 0;
    bool IncludeVertexHandles = false;
    uint32_t VertexURBEntryReadLength = 0;
    uint32_t OutputTopology = 0;
    uint32_t OutputVertexSize = 0;
    uint32_t DispatchGRFStartRegisterForURBData54 = 0;
    bool Enable = false;
    bool DiscardAdjacency = false;
    uint32_t ReorderMode = 0;
    uint32_t Hint = 0;
    bool IncludePrimitiveID = false;
    uint32_t InvocationsIncrementValue = 0;
    bool StatisticsEnable = false;
    uint32_t DispatchMode = 0;
    uint32_t DefaultStreamId = 0;
    uint32_t InstanceControl = 0;
    uint32_t ControlDataHeaderSize = 0;
    uint32_t MaximumNumberofThreads = 0;
    uint32_t StaticOutputVertexCount = 0;
    bool StaticOutput = false;
    uint32_t ControlDataFormat = 0;
    uint32_t UserClipDistanceCullTestEnableBitmask = 0;
    uint32_t UserClipDistanceClipTestEnableBitmask = 0;
    uint32_t VertexURBEntryOutputLength = 0;
    uint32_t VertexURBEntryOutputReadOffset = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        detail::put2(dw + 1, detail::a(KernelStartPointer, 6, 63));
        dw[3] |= uint32_t(detail::u(ExpectedVertexCount, 0, 5));
        dw[3] |= uint32_t(detail::u(SoftwareExceptionEnable, 7, 7));
        dw[3] |= uint32_t(detail::u(MaskStackExceptionEnable, 11, 11));
        dw[3] |= uint32_t(detail::u(AccessesUAV, 12, 12));
        dw[3] |= uint32_t(detail::u(IllegalOpcodeExceptionEnable, 13, 13));
        dw[3] |= uint32_t(detail::u(FloatingPointMode, 16, 16));
        dw[3] |= uint32_t(detail::u(ThreadDispatchPriority, 17, 17));
        dw[3] |= uint32_t(detail::u(BindingTableEntryCount, 18, 25));
        dw[3] |= uint32_t(detail::u(SamplerCount, 27, 29));
        dw[3] |= uint32_t(detail::u(VectorMaskEnable, 30, 30));
        dw[3] |= uint32_t(detail::u(SingleProgramFlow, 31, 31));
        dw[4] |= uint32_t(detail::u(PerThreadScratchSpace, 0, 3));
        detail::put2(dw + 4, detail::a(ScratchSpaceBasePointer, 10, 63));
        dw[6] |= uint32_t(detail::u(DispatchGRFStartRegisterForURBData, 0, 3));
        dw[6] |= uint32_t(detail::u(VertexURBEntryReadOffset, 4, 9));
        dw[6] |= uint32_t(detail::u(IncludeVertexHandles, 10, 10));
        dw[6] |= uint32_t(detail::u(VertexURBEntryReadLength, 11, 16));
        dw[6] |= uint32_t(detail::u(OutputTopology, 17, 22));
        dw[6] |= uint32_t(detail::u(OutputVertexSize, 23, 28));
        dw[6] |= uint32_t(detail::u(DispatchGRFStartRegisterForURBData54, 29, 30));
        dw[7] |= uint32_t(detail::u(Enable, 0, 0));
        dw[7] |= uint32_t(detail::u(DiscardAdjacency, 1, 1));
        dw[7] |= uint32_t(detail::u(ReorderMode, 2, 2));
        dw[7] |= uint32_t(detail::u(Hint, 3, 3));
        dw[7] |= uint32_t(detail::u(IncludePrimitiveID, 4, 4));
        dw[7] |= uint32_t(detail::u(InvocationsIncrementValue, 5, 9));
        dw[7] |= uint32_t(detail::u(StatisticsEnable, 10, 10));
        dw[7] |= uint32_t(detail::u(DispatchMode, 11, 12));
        dw[7] |= uint32_t(detail::u(DefaultStreamId, 13, 14));
        dw[7] |= uint32_t(detail::u(InstanceControl, 15, 19));
        dw[7] |= uint32_t(detail::u(ControlDataHeaderSize, 20, 23));
        dw[8] |= uint32_t(detail::u(MaximumNumberofThreads, 0, 8));
        dw[8] |= uint32_t(detail::u(StaticOutputVertexCount, 16, 26));
        dw[8] |= uint32_t(detail::u(StaticOutput, 30, 30));
        dw[8] |= uint32_t(detail::u(ControlDataFormat, 31, 31));
        dw[9] |= uint32_t(detail::u(UserClipDistanceCullTestEnableBitmask, 0, 7));
        dw[9] |= uint32_t(detail::u(UserClipDistanceClipTestEnableBitmask, 8, 15));
        dw[9] |= uint32_t(detail::u(VertexURBEntryOutputLength, 16, 20));
        dw[9] |= uint32_t(detail::u(VertexURBEntryOutputReadOffset, 21, 26));
    }
};

// instruction 3DSTATE_STREAMOUT (gen80.xml)
struct T3DSTATE_STREAMOUT {
    static constexpr uint32_t kLength = 5;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t Resreved = 1;
    static constexpr uint32_t Force_Off = 2;
    static constexpr uint32_t Force_on = 3;
    static constexpr uint32_t LEADING = 0;
    static constexpr uint32_t TRAILING = 1;
    uint32_t DWordLength = 3;
    uint32_t _3DCommandSubOpcode = 30;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t ForceRendering = 0;
    bool SOStatisticsEnable = false;
    uint32_t ReorderMode = 0;
    uint32_t RenderStreamSelect = 0;
    bool RenderingDisable = false;
    bool SOFunctionEnable = false;
    uint32_t Stream0VertexReadLength = 0;
    uint32_t Stream0VertexReadOffset = 0;
    uint32_t Stream1VertexReadLength = 0;
    uint32_t Stream1VertexReadOffset = 0;
    uint32_t Stream2VertexReadLength = 0;
    uint32_t Stream2VertexReadOffset = 0;
    uint32_t Stream3VertexReadLength = 0;
    uint32_t Stream3VertexReadOffset = 0;
    uint32_t Buffer0SurfacePitch = 0;
    uint32_t Buffer1SurfacePitch = 0;
    uint32_t Buffer2SurfacePitch = 0;
    uint32_t Buffer3SurfacePitch = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(ForceRendering, 23, 24));
        dw[1] |= uint32_t(detail::u(SOStatisticsEnable, 25, 25));
        dw[1] |= uint32_t(detail::u(ReorderMode, 26, 26));
        dw[1] |= uint32_t(detail::u(RenderStreamSelect, 27, 28));
        dw[1] |= uint32_t(detail::u(RenderingDisable, 30, 30));
        dw[1] |= uint32_t(detail::u(SOFunctionEnable, 31, 31));
        dw[2] |= uint32_t(detail::u(Stream0VertexReadLength, 0, 4));
        dw[2] |= uint32_t(detail::u(Stream0VertexReadOffset, 5, 5));
        dw[2] |= uint32_t(detail::u(Stream1VertexReadLength, 8, 12));
        dw[2] |= uint32_t(detail::u(Stream1VertexReadOffset, 13, 13));
        dw[2] |= uint32_t(detail::u(Stream2VertexReadLength, 16, 20));
        dw[2] |= uint32_t(detail::u(Stream2VertexReadOffset, 21, 21));
        dw[2] |= uint32_t(detail::u(Stream3VertexReadLength, 24, 28));
        dw[2] |= uint32_t(detail::u(Stream3VertexReadOffset, 29, 29));
        dw[3] |= uint32_t(detail::u(Buffer0SurfacePitch, 0, 11));
        dw[3] |= uint32_t(detail::u(Buffer1SurfacePitch, 16, 27));
        dw[4] |= uint32_t(detail::u(Buffer2SurfacePitch, 0, 11));
        dw[4] |= uint32_t(detail::u(Buffer3SurfacePitch, 16, 27));
    }
};

// instruction 3DSTATE_CLIP (gen80.xml)
struct T3DSTATE_CLIP {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t _8Bit = 0;
    static constexpr uint32_t _4Bit = 1;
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
    bool ForceClipMode = false;
    bool ForceUserClipDistanceClipTestEnableBitmask = false;
    bool EarlyCullEnable = false;
    uint32_t VertexSubPixelPrecisionSelect = 0;
    bool ForceUserClipDistanceCullTestEnableBitmask = false;
    uint32_t TriangleFanProvokingVertexSelect = 0;
    uint32_t LineStripListProvokingVertexSelect = 0;
    uint32_t TriangleStripListProvokingVertexSelect = 0;
    bool NonPerspectiveBarycentricEnable = false;
    bool PerspectiveDivideDisable = false;
    uint32_t ClipMode = 0;
    uint32_t UserClipDistanceClipTestEnableBitmask = 0;
    bool GuardbandClipTestEnable = false;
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
        dw[1] |= uint32_t(detail::u(ForceClipMode, 16, 16));
        dw[1] |= uint32_t(detail::u(ForceUserClipDistanceClipTestEnableBitmask, 17, 17));
        dw[1] |= uint32_t(detail::u(EarlyCullEnable, 18, 18));
        dw[1] |= uint32_t(detail::u(VertexSubPixelPrecisionSelect, 19, 19));
        dw[1] |= uint32_t(detail::u(ForceUserClipDistanceCullTestEnableBitmask, 20, 20));
        dw[2] |= uint32_t(detail::u(TriangleFanProvokingVertexSelect, 0, 1));
        dw[2] |= uint32_t(detail::u(LineStripListProvokingVertexSelect, 2, 3));
        dw[2] |= uint32_t(detail::u(TriangleStripListProvokingVertexSelect, 4, 5));
        dw[2] |= uint32_t(detail::u(NonPerspectiveBarycentricEnable, 8, 8));
        dw[2] |= uint32_t(detail::u(PerspectiveDivideDisable, 9, 9));
        dw[2] |= uint32_t(detail::u(ClipMode, 13, 15));
        dw[2] |= uint32_t(detail::u(UserClipDistanceClipTestEnableBitmask, 16, 23));
        dw[2] |= uint32_t(detail::u(GuardbandClipTestEnable, 26, 26));
        dw[2] |= uint32_t(detail::u(ViewportXYClipTestEnable, 28, 28));
        dw[2] |= uint32_t(detail::u(APIMode, 30, 30));
        dw[2] |= uint32_t(detail::u(ClipEnable, 31, 31));
        dw[3] |= uint32_t(detail::u(MaximumVPIndex, 0, 3));
        dw[3] |= uint32_t(detail::u(ForceZeroRTAIndexEnable, 5, 5));
        dw[3] |= uint32_t(detail::uf(MaximumPointWidth, 6, 16, 3));
        dw[3] |= uint32_t(detail::uf(MinimumPointWidth, 17, 27, 3));
    }
};

// instruction 3DSTATE_SF (gen120.xml)
struct T3DSTATE_SF {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t _05pixels = 0;
    static constexpr uint32_t _10pixels = 1;
    static constexpr uint32_t _20pixels = 2;
    static constexpr uint32_t _40pixels = 3;
    static constexpr uint32_t BlockDerefSize32 = 0;
    static constexpr uint32_t PerPolyDerefMode = 1;
    static constexpr uint32_t BlockDerefSize8 = 2;
    static constexpr uint32_t Vertex = 0;
    static constexpr uint32_t State = 1;
    static constexpr uint32_t _8Bit = 0;
    static constexpr uint32_t _4Bit = 1;
    static constexpr uint32_t AALINEDISTANCE_TRUE = 1;
    uint32_t DWordLength = 2;
    uint32_t _3DCommandSubOpcode = 19;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    bool ViewportTransformEnable = false;
    bool StatisticsEnable = false;
    bool LegacyGlobalDepthBiasEnable = false;
    float LineWidth = 0.0f;
    uint32_t LineEndCapAntialiasingRegionWidth = 0;
    uint32_t DerefBlockSize = 0;
    float PointWidth = 0.0f;
    uint32_t PointWidthSource = 0;
    uint32_t VertexSubPixelPrecisionSelect = 0;
    bool SmoothPointEnable = false;
    uint32_t AALineDistanceMode = 0;
    uint32_t TriangleFanProvokingVertexSelect = 0;
    uint32_t LineStripListProvokingVertexSelect = 0;
    uint32_t TriangleStripListProvokingVertexSelect = 0;
    bool LastPixelEnable = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(ViewportTransformEnable, 1, 1));
        dw[1] |= uint32_t(detail::u(StatisticsEnable, 10, 10));
        dw[1] |= uint32_t(detail::u(LegacyGlobalDepthBiasEnable, 11, 11));
        dw[1] |= uint32_t(detail::uf(LineWidth, 12, 29, 7));
        dw[2] |= uint32_t(detail::u(LineEndCapAntialiasingRegionWidth, 16, 17));
        dw[2] |= uint32_t(detail::u(DerefBlockSize, 29, 30));
        dw[3] |= uint32_t(detail::uf(PointWidth, 0, 10, 3));
        dw[3] |= uint32_t(detail::u(PointWidthSource, 11, 11));
        dw[3] |= uint32_t(detail::u(VertexSubPixelPrecisionSelect, 12, 12));
        dw[3] |= uint32_t(detail::u(SmoothPointEnable, 13, 13));
        dw[3] |= uint32_t(detail::u(AALineDistanceMode, 14, 14));
        dw[3] |= uint32_t(detail::u(TriangleFanProvokingVertexSelect, 25, 26));
        dw[3] |= uint32_t(detail::u(LineStripListProvokingVertexSelect, 27, 28));
        dw[3] |= uint32_t(detail::u(TriangleStripListProvokingVertexSelect, 29, 30));
        dw[3] |= uint32_t(detail::u(LastPixelEnable, 31, 31));
    }
};

// instruction 3DSTATE_RASTER (gen90.xml)
struct T3DSTATE_RASTER {
    static constexpr uint32_t kLength = 5;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t FILL_MODE_SOLID = 0;
    static constexpr uint32_t FILL_MODE_WIREFRAME = 1;
    static constexpr uint32_t FILL_MODE_POINT = 2;
    static constexpr uint32_t MSRASTMODE_OFF_PIXEL = 0;
    static constexpr uint32_t MSRASTMODE_OFF_PATTERN = 1;
    static constexpr uint32_t MSRASTMODE_ON_PIXEL = 2;
    static constexpr uint32_t MSRASTMODE_ON_PATTERN = 3;
    static constexpr uint32_t CULLMODE_BOTH = 0;
    static constexpr uint32_t CULLMODE_NONE = 1;
    static constexpr uint32_t CULLMODE_FRONT = 2;
    static constexpr uint32_t CULLMODE_BACK = 3;
    static constexpr uint32_t FSC_NUMRASTSAMPLES_0 = 0;
    static constexpr uint32_t FSC_NUMRASTSAMPLES_1 = 1;
    static constexpr uint32_t FSC_NUMRASTSAMPLES_2 = 2;
    static constexpr uint32_t FSC_NUMRASTSAMPLES_4 = 3;
    static constexpr uint32_t FSC_NUMRASTSAMPLES_8 = 4;
    static constexpr uint32_t FSC_NUMRASTSAMPLES_16 = 5;
    static constexpr uint32_t Clockwise = 0;
    static constexpr uint32_t CounterClockwise = 1;
    static constexpr uint32_t DX9OGL = 0;
    static constexpr uint32_t DX100 = 1;
    static constexpr uint32_t DX101 = 2;
    uint32_t DWordLength = 3;
    uint32_t _3DCommandSubOpcode = 80;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    bool ViewportZNearClipTestEnable = false;
    bool ScissorRectangleEnable = false;
    bool AntialiasingEnable = false;
    uint32_t BackFaceFillMode = 0;
    uint32_t FrontFaceFillMode = 0;
    bool GlobalDepthOffsetEnablePoint = false;
    bool GlobalDepthOffsetEnableWireframe = false;
    bool GlobalDepthOffsetEnableSolid = false;
    uint32_t DXMultisampleRasterizationMode = 0;
    bool DXMultisampleRasterizationEnable = false;
    bool SmoothPointEnable = false;
    uint32_t ForceMultisampling = 0;
    uint32_t CullMode = 0;
    uint32_t ForcedSampleCount = 0;
    uint32_t FrontWinding = 0;
    uint32_t APIMode = 0;
    bool ConservativeRasterizationEnable = false;
    bool ViewportZFarClipTestEnable = false;
    float GlobalDepthOffsetConstant = 0.0f;
    float GlobalDepthOffsetScale = 0.0f;
    float GlobalDepthOffsetClamp = 0.0f;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(ViewportZNearClipTestEnable, 0, 0));
        dw[1] |= uint32_t(detail::u(ScissorRectangleEnable, 1, 1));
        dw[1] |= uint32_t(detail::u(AntialiasingEnable, 2, 2));
        dw[1] |= uint32_t(detail::u(BackFaceFillMode, 3, 4));
        dw[1] |= uint32_t(detail::u(FrontFaceFillMode, 5, 6));
        dw[1] |= uint32_t(detail::u(GlobalDepthOffsetEnablePoint, 7, 7));
        dw[1] |= uint32_t(detail::u(GlobalDepthOffsetEnableWireframe, 8, 8));
        dw[1] |= uint32_t(detail::u(GlobalDepthOffsetEnableSolid, 9, 9));
        dw[1] |= uint32_t(detail::u(DXMultisampleRasterizationMode, 10, 11));
        dw[1] |= uint32_t(detail::u(DXMultisampleRasterizationEnable, 12, 12));
        dw[1] |= uint32_t(detail::u(SmoothPointEnable, 13, 13));
        dw[1] |= uint32_t(detail::u(ForceMultisampling, 14, 14));
        dw[1] |= uint32_t(detail::u(CullMode, 16, 17));
        dw[1] |= uint32_t(detail::u(ForcedSampleCount, 18, 20));
        dw[1] |= uint32_t(detail::u(FrontWinding, 21, 21));
        dw[1] |= uint32_t(detail::u(APIMode, 22, 23));
        dw[1] |= uint32_t(detail::u(ConservativeRasterizationEnable, 24, 24));
        dw[1] |= uint32_t(detail::u(ViewportZFarClipTestEnable, 26, 26));
        dw[2] |= uint32_t(detail::f(GlobalDepthOffsetConstant, 0));
        dw[3] |= uint32_t(detail::f(GlobalDepthOffsetScale, 0));
        dw[4] |= uint32_t(detail::f(GlobalDepthOffsetClamp, 0));
    }
};

// instruction 3DSTATE_SBE (gen90.xml)
struct T3DSTATE_SBE {
    static constexpr uint32_t kLength = 6;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t UPPERLEFT = 0;
    static constexpr uint32_t LOWERLEFT = 1;
    static constexpr uint32_t ACTIVE_COMPONENT_DISABLED = 0;
    static constexpr uint32_t ACTIVE_COMPONENT_XY = 1;
    static constexpr uint32_t ACTIVE_COMPONENT_XYZ = 2;
    static constexpr uint32_t ACTIVE_COMPONENT_XYZW = 3;
    uint32_t DWordLength = 4;
    uint32_t _3DCommandSubOpcode = 31;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t PrimitiveIDOverrideAttributeSelect = 0;
    uint32_t VertexURBEntryReadOffset = 0;
    uint32_t VertexURBEntryReadLength = 0;
    bool PrimitiveIDOverrideComponentX = false;
    bool PrimitiveIDOverrideComponentY = false;
    bool PrimitiveIDOverrideComponentZ = false;
    bool PrimitiveIDOverrideComponentW = false;
    uint32_t PointSpriteTextureCoordinateOrigin = 0;
    bool AttributeSwizzleEnable = false;
    uint32_t NumberofSFOutputAttributes = 0;
    bool ForceVertexURBEntryReadOffset = false;
    bool ForceVertexURBEntryReadLength = false;
    uint32_t PointSpriteTextureCoordinateEnable = 0;
    uint32_t ConstantInterpolationEnable = 0;
    uint32_t AttributeActiveComponentFormat[32]{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(PrimitiveIDOverrideAttributeSelect, 0, 4));
        dw[1] |= uint32_t(detail::u(VertexURBEntryReadOffset, 5, 10));
        dw[1] |= uint32_t(detail::u(VertexURBEntryReadLength, 11, 15));
        dw[1] |= uint32_t(detail::u(PrimitiveIDOverrideComponentX, 16, 16));
        dw[1] |= uint32_t(detail::u(PrimitiveIDOverrideComponentY, 17, 17));
        dw[1] |= uint32_t(detail::u(PrimitiveIDOverrideComponentZ, 18, 18));
        dw[1] |= uint32_t(detail::u(PrimitiveIDOverrideComponentW, 19, 19));
        dw[1] |= uint32_t(detail::u(PointSpriteTextureCoordinateOrigin, 20, 20));
        dw[1] |= uint32_t(detail::u(AttributeSwizzleEnable, 21, 21));
        dw[1] |= uint32_t(detail::u(NumberofSFOutputAttributes, 22, 27));
        dw[1] |= uint32_t(detail::u(ForceVertexURBEntryReadOffset, 28, 28));
        dw[1] |= uint32_t(detail::u(ForceVertexURBEntryReadLength, 29, 29));
        dw[2] |= uint32_t(detail::u(PointSpriteTextureCoordinateEnable, 0, 31));
        dw[3] |= uint32_t(detail::u(ConstantInterpolationEnable, 0, 31));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[0], 0, 1));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[1], 2, 3));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[2], 4, 5));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[3], 6, 7));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[4], 8, 9));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[5], 10, 11));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[6], 12, 13));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[7], 14, 15));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[8], 16, 17));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[9], 18, 19));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[10], 20, 21));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[11], 22, 23));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[12], 24, 25));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[13], 26, 27));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[14], 28, 29));
        dw[4] |= uint32_t(detail::u(AttributeActiveComponentFormat[15], 30, 31));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[16], 0, 1));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[17], 2, 3));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[18], 4, 5));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[19], 6, 7));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[20], 8, 9));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[21], 10, 11));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[22], 12, 13));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[23], 14, 15));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[24], 16, 17));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[25], 18, 19));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[26], 20, 21));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[27], 22, 23));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[28], 24, 25));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[29], 26, 27));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[30], 28, 29));
        dw[5] |= uint32_t(detail::u(AttributeActiveComponentFormat[31], 30, 31));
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

// instruction 3DSTATE_SBE_SWIZ (gen80.xml)
struct T3DSTATE_SBE_SWIZ {
    static constexpr uint32_t kLength = 11;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 9;
    uint32_t _3DCommandSubOpcode = 81;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    SF_OUTPUT_ATTRIBUTE_DETAIL Attribute[16]{};
    uint32_t AttributeWrapShortestEnables[16]{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::st(Attribute[0], 0, 15));
        dw[1] |= uint32_t(detail::st(Attribute[1], 16, 31));
        dw[2] |= uint32_t(detail::st(Attribute[2], 0, 15));
        dw[2] |= uint32_t(detail::st(Attribute[3], 16, 31));
        dw[3] |= uint32_t(detail::st(Attribute[4], 0, 15));
        dw[3] |= uint32_t(detail::st(Attribute[5], 16, 31));
        dw[4] |= uint32_t(detail::st(Attribute[6], 0, 15));
        dw[4] |= uint32_t(detail::st(Attribute[7], 16, 31));
        dw[5] |= uint32_t(detail::st(Attribute[8], 0, 15));
        dw[5] |= uint32_t(detail::st(Attribute[9], 16, 31));
        dw[6] |= uint32_t(detail::st(Attribute[10], 0, 15));
        dw[6] |= uint32_t(detail::st(Attribute[11], 16, 31));
        dw[7] |= uint32_t(detail::st(Attribute[12], 0, 15));
        dw[7] |= uint32_t(detail::st(Attribute[13], 16, 31));
        dw[8] |= uint32_t(detail::st(Attribute[14], 0, 15));
        dw[8] |= uint32_t(detail::st(Attribute[15], 16, 31));
        dw[9] |= uint32_t(detail::u(AttributeWrapShortestEnables[0], 0, 3));
        dw[9] |= uint32_t(detail::u(AttributeWrapShortestEnables[1], 4, 7));
        dw[9] |= uint32_t(detail::u(AttributeWrapShortestEnables[2], 8, 11));
        dw[9] |= uint32_t(detail::u(AttributeWrapShortestEnables[3], 12, 15));
        dw[9] |= uint32_t(detail::u(AttributeWrapShortestEnables[4], 16, 19));
        dw[9] |= uint32_t(detail::u(AttributeWrapShortestEnables[5], 20, 23));
        dw[9] |= uint32_t(detail::u(AttributeWrapShortestEnables[6], 24, 27));
        dw[9] |= uint32_t(detail::u(AttributeWrapShortestEnables[7], 28, 31));
        dw[10] |= uint32_t(detail::u(AttributeWrapShortestEnables[8], 0, 3));
        dw[10] |= uint32_t(detail::u(AttributeWrapShortestEnables[9], 4, 7));
        dw[10] |= uint32_t(detail::u(AttributeWrapShortestEnables[10], 8, 11));
        dw[10] |= uint32_t(detail::u(AttributeWrapShortestEnables[11], 12, 15));
        dw[10] |= uint32_t(detail::u(AttributeWrapShortestEnables[12], 16, 19));
        dw[10] |= uint32_t(detail::u(AttributeWrapShortestEnables[13], 20, 23));
        dw[10] |= uint32_t(detail::u(AttributeWrapShortestEnables[14], 24, 27));
        dw[10] |= uint32_t(detail::u(AttributeWrapShortestEnables[15], 28, 31));
    }
};

// instruction 3DSTATE_WM (gen80.xml)
struct T3DSTATE_WM {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t ForceOff = 1;
    static constexpr uint32_t ForceON = 2;
    static constexpr uint32_t RASTRULE_UPPER_LEFT = 0;
    static constexpr uint32_t RASTRULE_UPPER_RIGHT = 1;
    static constexpr uint32_t _05pixels = 0;
    static constexpr uint32_t _10pixels = 1;
    static constexpr uint32_t _20pixels = 2;
    static constexpr uint32_t _40pixels = 3;
    static constexpr uint32_t BIM_PERSPECTIVE_PIXEL = 1;
    static constexpr uint32_t BIM_PERSPECTIVE_CENTROID = 2;
    static constexpr uint32_t BIM_PERSPECTIVE_SAMPLE = 4;
    static constexpr uint32_t BIM_LINEAR_PIXEL = 8;
    static constexpr uint32_t BIM_LINEAR_CENTROID = 16;
    static constexpr uint32_t BIM_LINEAR_SAMPLE = 32;
    static constexpr uint32_t INTERP_PIXEL = 0;
    static constexpr uint32_t INTERP_CENTROID = 2;
    static constexpr uint32_t INTERP_SAMPLE = 3;
    static constexpr uint32_t EDSC_NORMAL = 0;
    static constexpr uint32_t EDSC_PSEXEC = 1;
    static constexpr uint32_t EDSC_PREPS = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 20;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t ForceKillPixelEnable = 0;
    uint32_t PointRasterizationRule = 0;
    bool LineStippleEnable = false;
    bool PolygonStippleEnable = false;
    uint32_t LineAntialiasingRegionWidth = 0;
    uint32_t LineEndCapAntialiasingRegionWidth = 0;
    uint32_t BarycentricInterpolationMode = 0;
    uint32_t PositionZWInterpolationMode = 0;
    uint32_t ForceThreadDispatchEnable = 0;
    uint32_t EarlyDepthStencilControl = 0;
    bool LegacyDiamondLineRasterization = false;
    bool LegacyHierarchicalDepthBufferResolveEnable = false;
    bool LegacyDepthBufferResolveEnable = false;
    bool LegacyDepthBufferClearEnable = false;
    bool StatisticsEnable = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(ForceKillPixelEnable, 0, 1));
        dw[1] |= uint32_t(detail::u(PointRasterizationRule, 2, 2));
        dw[1] |= uint32_t(detail::u(LineStippleEnable, 3, 3));
        dw[1] |= uint32_t(detail::u(PolygonStippleEnable, 4, 4));
        dw[1] |= uint32_t(detail::u(LineAntialiasingRegionWidth, 6, 7));
        dw[1] |= uint32_t(detail::u(LineEndCapAntialiasingRegionWidth, 8, 9));
        dw[1] |= uint32_t(detail::u(BarycentricInterpolationMode, 11, 16));
        dw[1] |= uint32_t(detail::u(PositionZWInterpolationMode, 17, 18));
        dw[1] |= uint32_t(detail::u(ForceThreadDispatchEnable, 19, 20));
        dw[1] |= uint32_t(detail::u(EarlyDepthStencilControl, 21, 22));
        dw[1] |= uint32_t(detail::u(LegacyDiamondLineRasterization, 26, 26));
        dw[1] |= uint32_t(detail::u(LegacyHierarchicalDepthBufferResolveEnable, 27, 27));
        dw[1] |= uint32_t(detail::u(LegacyDepthBufferResolveEnable, 28, 28));
        dw[1] |= uint32_t(detail::u(LegacyDepthBufferClearEnable, 30, 30));
        dw[1] |= uint32_t(detail::u(StatisticsEnable, 31, 31));
    }
};

// instruction 3DSTATE_WM_HZ_OP (gen120.xml)
struct T3DSTATE_WM_HZ_OP {
    static constexpr uint32_t kLength = 5;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 3;
    uint32_t _3DCommandSubOpcode = 82;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t NumberofMultisamples = 0;
    uint32_t StencilClearValue = 0;
    bool StencilBufferResolveEnable = false;
    bool FullSurfaceDepthandStencilClear = false;
    bool PixelPositionOffsetEnable = false;
    bool HierarchicalDepthBufferResolveEnable = false;
    bool DepthBufferResolveEnable = false;
    bool ScissorRectangleEnable = false;
    bool DepthBufferClearEnable = false;
    bool StencilBufferClearEnable = false;
    uint32_t ClearRectangleXMin = 0;
    uint32_t ClearRectangleYMin = 0;
    uint32_t ClearRectangleXMax = 0;
    uint32_t ClearRectangleYMax = 0;
    uint32_t SampleMask = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(NumberofMultisamples, 13, 15));
        dw[1] |= uint32_t(detail::u(StencilClearValue, 16, 23));
        dw[1] |= uint32_t(detail::u(StencilBufferResolveEnable, 24, 24));
        dw[1] |= uint32_t(detail::u(FullSurfaceDepthandStencilClear, 25, 25));
        dw[1] |= uint32_t(detail::u(PixelPositionOffsetEnable, 26, 26));
        dw[1] |= uint32_t(detail::u(HierarchicalDepthBufferResolveEnable, 27, 27));
        dw[1] |= uint32_t(detail::u(DepthBufferResolveEnable, 28, 28));
        dw[1] |= uint32_t(detail::u(ScissorRectangleEnable, 29, 29));
        dw[1] |= uint32_t(detail::u(DepthBufferClearEnable, 30, 30));
        dw[1] |= uint32_t(detail::u(StencilBufferClearEnable, 31, 31));
        dw[2] |= uint32_t(detail::u(ClearRectangleXMin, 0, 15));
        dw[2] |= uint32_t(detail::u(ClearRectangleYMin, 16, 31));
        dw[3] |= uint32_t(detail::u(ClearRectangleXMax, 0, 15));
        dw[3] |= uint32_t(detail::u(ClearRectangleYMax, 16, 31));
        dw[4] |= uint32_t(detail::u(SampleMask, 0, 15));
    }
};

// instruction 3DSTATE_PS (gen120.xml)
struct T3DSTATE_PS {
    static constexpr uint32_t kLength = 12;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t RTNE = 0;
    static constexpr uint32_t RU = 1;
    static constexpr uint32_t RD = 2;
    static constexpr uint32_t RTZ = 3;
    static constexpr uint32_t IEEE754 = 0;
    static constexpr uint32_t Alternate = 1;
    static constexpr uint32_t High = 1;
    static constexpr uint32_t FlushedtoZero = 0;
    static constexpr uint32_t Retained = 1;
    static constexpr uint32_t NoSamplers = 0;
    static constexpr uint32_t _14Samplers = 1;
    static constexpr uint32_t _58Samplers = 2;
    static constexpr uint32_t _912Samplers = 3;
    static constexpr uint32_t _1316Samplers = 4;
    static constexpr uint32_t POSOFFSET_NONE = 0;
    static constexpr uint32_t POSOFFSET_CENTROID = 2;
    static constexpr uint32_t POSOFFSET_SAMPLE = 3;
    static constexpr uint32_t RESOLVE_DISABLED = 0;
    static constexpr uint32_t RESOLVE_PARTIAL = 1;
    static constexpr uint32_t FAST_CLEAR_0 = 2;
    static constexpr uint32_t RESOLVE_FULL = 3;
    uint32_t DWordLength = 10;
    uint32_t _3DCommandSubOpcode = 32;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t KernelStartPointer0 = 0;
    bool SoftwareExceptionEnable = false;
    bool MaskStackExceptionEnable = false;
    bool IllegalOpcodeExceptionEnable = false;
    uint32_t RoundingMode = 0;
    uint32_t FloatingPointMode = 0;
    uint32_t ThreadDispatchPriority = 0;
    uint32_t BindingTableEntryCount = 0;
    uint32_t SinglePrecisionDenormalMode = 0;
    uint32_t SamplerCount = 0;
    bool VectorMaskEnable = false;
    bool SingleProgramFlow = false;
    uint32_t PerThreadScratchSpace = 0;
    uint64_t ScratchSpaceBasePointer = 0;
    bool _8PixelDispatchEnable = false;
    bool _16PixelDispatchEnable = false;
    bool _32PixelDispatchEnable = false;
    uint32_t PositionXYOffsetSelect = 0;
    bool DualSIMD8DispatchEnable = false;
    uint32_t RenderTargetResolveType = 0;
    bool RenderTargetFastClearEnable = false;
    bool OverlappingSubspansEnable = false;
    bool PushConstantEnable = false;
    uint32_t MaximumNumberofThreadsPerPSD = 0;
    uint32_t DispatchGRFStartRegisterForConstantSetupData2 = 0;
    uint32_t DispatchGRFStartRegisterForConstantSetupData1 = 0;
    uint32_t DispatchGRFStartRegisterForConstantSetupData0 = 0;
    uint64_t KernelStartPointer1 = 0;
    uint64_t KernelStartPointer2 = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        detail::put2(dw + 1, detail::a(KernelStartPointer0, 6, 63));
        dw[3] |= uint32_t(detail::u(SoftwareExceptionEnable, 7, 7));
        dw[3] |= uint32_t(detail::u(MaskStackExceptionEnable, 11, 11));
        dw[3] |= uint32_t(detail::u(IllegalOpcodeExceptionEnable, 13, 13));
        dw[3] |= uint32_t(detail::u(RoundingMode, 14, 15));
        dw[3] |= uint32_t(detail::u(FloatingPointMode, 16, 16));
        dw[3] |= uint32_t(detail::u(ThreadDispatchPriority, 17, 17));
        dw[3] |= uint32_t(detail::u(BindingTableEntryCount, 18, 25));
        dw[3] |= uint32_t(detail::u(SinglePrecisionDenormalMode, 26, 26));
        dw[3] |= uint32_t(detail::u(SamplerCount, 27, 29));
        dw[3] |= uint32_t(detail::u(VectorMaskEnable, 30, 30));
        dw[3] |= uint32_t(detail::u(SingleProgramFlow, 31, 31));
        dw[4] |= uint32_t(detail::u(PerThreadScratchSpace, 0, 3));
        detail::put2(dw + 4, detail::a(ScratchSpaceBasePointer, 10, 63));
        dw[6] |= uint32_t(detail::u(_8PixelDispatchEnable, 0, 0));
        dw[6] |= uint32_t(detail::u(_16PixelDispatchEnable, 1, 1));
        dw[6] |= uint32_t(detail::u(_32PixelDispatchEnable, 2, 2));
        dw[6] |= uint32_t(detail::u(PositionXYOffsetSelect, 3, 4));
        dw[6] |= uint32_t(detail::u(DualSIMD8DispatchEnable, 5, 5));
        dw[6] |= uint32_t(detail::u(RenderTargetResolveType, 6, 7));
        dw[6] |= uint32_t(detail::u(RenderTargetFastClearEnable, 8, 8));
        dw[6] |= uint32_t(detail::u(OverlappingSubspansEnable, 9, 9));
        dw[6] |= uint32_t(detail::u(PushConstantEnable, 11, 11));
        dw[6] |= uint32_t(detail::u(MaximumNumberofThreadsPerPSD, 23, 31));
        dw[7] |= uint32_t(detail::u(DispatchGRFStartRegisterForConstantSetupData2, 0, 6));
        dw[7] |= uint32_t(detail::u(DispatchGRFStartRegisterForConstantSetupData1, 8, 14));
        dw[7] |= uint32_t(detail::u(DispatchGRFStartRegisterForConstantSetupData0, 16, 22));
        detail::put2(dw + 8, detail::a(KernelStartPointer1, 6, 63));
        detail::put2(dw + 10, detail::a(KernelStartPointer2, 6, 63));
    }
};

// instruction 3DSTATE_PS_EXTRA (gen110.xml)
struct T3DSTATE_PS_EXTRA {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t ICMS_NONE = 0;
    static constexpr uint32_t ICMS_NORMAL = 1;
    static constexpr uint32_t ICMS_INNER_CONSERVATIVE = 2;
    static constexpr uint32_t ICMS_DEPTH_COVERAGE = 3;
    static constexpr uint32_t PSCDEPTH_OFF = 0;
    static constexpr uint32_t PSCDEPTH_ON = 1;
    static constexpr uint32_t PSCDEPTH_ON_GE = 2;
    static constexpr uint32_t PSCDEPTH_ON_LE = 3;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 79;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t InputCoverageMaskState = 0;
    bool PixelShaderHasUAV = false;
    bool PixelShaderPullsBary = false;
    bool PixelShaderIsPerCoarsePixel = false;
    bool PixelShaderComputesStencil = false;
    bool PixelShaderIsPerSample = false;
    bool PixelShaderDisablesAlphaToCoverage = false;
    bool AttributeEnable = false;
    bool SimplePSHint = false;
    bool PixelShaderRequiresSubpixelSampleOffsets = false;
    bool PixelShaderRequiresNonPerspectiveBaryPlaneCoefficients = false;
    bool PixelShaderRequiresPerspectiveBaryPlaneCoefficients = false;
    bool PixelShaderRequiresSourceDepthandorWPlaneCoefficients = false;
    bool PixelShaderRequiresRequestedCoarsePixelShadingSize = false;
    bool PixelShaderUsesSourceW = false;
    bool PixelShaderUsesSourceDepth = false;
    bool ForceComputedDepth = false;
    uint32_t PixelShaderComputedDepthMode = 0;
    bool PixelShaderKillsPixel = false;
    bool oMaskPresenttoRenderTarget = false;
    bool PixelShaderValid = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(InputCoverageMaskState, 0, 1));
        dw[1] |= uint32_t(detail::u(PixelShaderHasUAV, 2, 2));
        dw[1] |= uint32_t(detail::u(PixelShaderPullsBary, 3, 3));
        dw[1] |= uint32_t(detail::u(PixelShaderIsPerCoarsePixel, 4, 4));
        dw[1] |= uint32_t(detail::u(PixelShaderComputesStencil, 5, 5));
        dw[1] |= uint32_t(detail::u(PixelShaderIsPerSample, 6, 6));
        dw[1] |= uint32_t(detail::u(PixelShaderDisablesAlphaToCoverage, 7, 7));
        dw[1] |= uint32_t(detail::u(AttributeEnable, 8, 8));
        dw[1] |= uint32_t(detail::u(SimplePSHint, 9, 9));
        dw[1] |= uint32_t(detail::u(PixelShaderRequiresSubpixelSampleOffsets, 18, 18));
        dw[1] |= uint32_t(detail::u(PixelShaderRequiresNonPerspectiveBaryPlaneCoefficients, 19, 19));
        dw[1] |= uint32_t(detail::u(PixelShaderRequiresPerspectiveBaryPlaneCoefficients, 20, 20));
        dw[1] |= uint32_t(detail::u(PixelShaderRequiresSourceDepthandorWPlaneCoefficients, 21, 21));
        dw[1] |= uint32_t(detail::u(PixelShaderRequiresRequestedCoarsePixelShadingSize, 22, 22));
        dw[1] |= uint32_t(detail::u(PixelShaderUsesSourceW, 23, 23));
        dw[1] |= uint32_t(detail::u(PixelShaderUsesSourceDepth, 24, 24));
        dw[1] |= uint32_t(detail::u(ForceComputedDepth, 25, 25));
        dw[1] |= uint32_t(detail::u(PixelShaderComputedDepthMode, 26, 27));
        dw[1] |= uint32_t(detail::u(PixelShaderKillsPixel, 28, 28));
        dw[1] |= uint32_t(detail::u(oMaskPresenttoRenderTarget, 29, 29));
        dw[1] |= uint32_t(detail::u(PixelShaderValid, 31, 31));
    }
};

// instruction 3DSTATE_PS_BLEND (gen90.xml)
struct T3DSTATE_PS_BLEND {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 77;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    bool IndependentAlphaBlendEnable = false;
    bool AlphaTestEnable = false;
    uint32_t DestinationBlendFactor = 0;
    uint32_t SourceBlendFactor = 0;
    uint32_t DestinationAlphaBlendFactor = 0;
    uint32_t SourceAlphaBlendFactor = 0;
    bool ColorBufferBlendEnable = false;
    bool HasWriteableRT = false;
    bool AlphaToCoverageEnable = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(IndependentAlphaBlendEnable, 7, 7));
        dw[1] |= uint32_t(detail::u(AlphaTestEnable, 8, 8));
        dw[1] |= uint32_t(detail::u(DestinationBlendFactor, 9, 13));
        dw[1] |= uint32_t(detail::u(SourceBlendFactor, 14, 18));
        dw[1] |= uint32_t(detail::u(DestinationAlphaBlendFactor, 19, 23));
        dw[1] |= uint32_t(detail::u(SourceAlphaBlendFactor, 24, 28));
        dw[1] |= uint32_t(detail::u(ColorBufferBlendEnable, 29, 29));
        dw[1] |= uint32_t(detail::u(HasWriteableRT, 30, 30));
        dw[1] |= uint32_t(detail::u(AlphaToCoverageEnable, 31, 31));
    }
};

// instruction 3DSTATE_BLEND_STATE_POINTERS (gen80.xml)
struct T3DSTATE_BLEND_STATE_POINTERS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 36;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    bool BlendStatePointerValid = false;
    uint64_t BlendStatePointer = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(BlendStatePointerValid, 0, 0));
        dw[1] |= uint32_t(detail::a(BlendStatePointer, 6, 31));
    }
};

// instruction 3DSTATE_CC_STATE_POINTERS (gen80.xml)
struct T3DSTATE_CC_STATE_POINTERS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 14;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    bool ColorCalcStatePointerValid = false;
    uint64_t ColorCalcStatePointer = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(ColorCalcStatePointerValid, 0, 0));
        dw[1] |= uint32_t(detail::a(ColorCalcStatePointer, 6, 31));
    }
};

// instruction 3DSTATE_WM_DEPTH_STENCIL (gen120.xml)
struct T3DSTATE_WM_DEPTH_STENCIL {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 2;
    bool StencilReferenceValueModifyDisable = false;
    bool StencilTestMaskModifyDisable = false;
    bool StencilWriteMaskModifyDisable = false;
    bool StencilStateModifyDisable = false;
    bool DepthStateModifyDisable = false;
    uint32_t _3DCommandSubOpcode = 78;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    bool DepthBufferWriteEnable = false;
    bool DepthTestEnable = false;
    bool StencilBufferWriteEnable = false;
    bool StencilTestEnable = false;
    bool DoubleSidedStencilEnable = false;
    uint32_t DepthTestFunction = 0;
    uint32_t StencilTestFunction = 0;
    uint32_t BackfaceStencilPassDepthPassOp = 0;
    uint32_t BackfaceStencilPassDepthFailOp = 0;
    uint32_t BackfaceStencilFailOp = 0;
    uint32_t BackfaceStencilTestFunction = 0;
    uint32_t StencilPassDepthPassOp = 0;
    uint32_t StencilPassDepthFailOp = 0;
    uint32_t StencilFailOp = 0;
    uint32_t BackfaceStencilWriteMask = 0;
    uint32_t BackfaceStencilTestMask = 0;
    uint32_t StencilWriteMask = 0;
    uint32_t StencilTestMask = 0;
    uint32_t BackfaceStencilReferenceValue = 0;
    uint32_t StencilReferenceValue = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(StencilReferenceValueModifyDisable, 8, 8));
        dw[0] |= uint32_t(detail::u(StencilTestMaskModifyDisable, 9, 9));
        dw[0] |= uint32_t(detail::u(StencilWriteMaskModifyDisable, 10, 10));
        dw[0] |= uint32_t(detail::u(StencilStateModifyDisable, 11, 11));
        dw[0] |= uint32_t(detail::u(DepthStateModifyDisable, 12, 12));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(DepthBufferWriteEnable, 0, 0));
        dw[1] |= uint32_t(detail::u(DepthTestEnable, 1, 1));
        dw[1] |= uint32_t(detail::u(StencilBufferWriteEnable, 2, 2));
        dw[1] |= uint32_t(detail::u(StencilTestEnable, 3, 3));
        dw[1] |= uint32_t(detail::u(DoubleSidedStencilEnable, 4, 4));
        dw[1] |= uint32_t(detail::u(DepthTestFunction, 5, 7));
        dw[1] |= uint32_t(detail::u(StencilTestFunction, 8, 10));
        dw[1] |= uint32_t(detail::u(BackfaceStencilPassDepthPassOp, 11, 13));
        dw[1] |= uint32_t(detail::u(BackfaceStencilPassDepthFailOp, 14, 16));
        dw[1] |= uint32_t(detail::u(BackfaceStencilFailOp, 17, 19));
        dw[1] |= uint32_t(detail::u(BackfaceStencilTestFunction, 20, 22));
        dw[1] |= uint32_t(detail::u(StencilPassDepthPassOp, 23, 25));
        dw[1] |= uint32_t(detail::u(StencilPassDepthFailOp, 26, 28));
        dw[1] |= uint32_t(detail::u(StencilFailOp, 29, 31));
        dw[2] |= uint32_t(detail::u(BackfaceStencilWriteMask, 0, 7));
        dw[2] |= uint32_t(detail::u(BackfaceStencilTestMask, 8, 15));
        dw[2] |= uint32_t(detail::u(StencilWriteMask, 16, 23));
        dw[2] |= uint32_t(detail::u(StencilTestMask, 24, 31));
        dw[3] |= uint32_t(detail::u(BackfaceStencilReferenceValue, 0, 7));
        dw[3] |= uint32_t(detail::u(StencilReferenceValue, 8, 15));
    }
};

// instruction 3DSTATE_DEPTH_BUFFER (gen120.xml)
struct T3DSTATE_DEPTH_BUFFER {
    static constexpr uint32_t kLength = 8;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t D32_FLOAT = 1;
    static constexpr uint32_t D24_UNORM_X8_UINT = 3;
    static constexpr uint32_t D16_UNORM = 5;
    static constexpr uint32_t SURFTYPE_2D = 1;
    static constexpr uint32_t SURFTYPE_CUBE = 3;
    static constexpr uint32_t SURFTYPE_NULL = 7;
    static constexpr uint32_t NONE = 0;
    static constexpr uint32_t TILEYF = 1;
    static constexpr uint32_t TILEYS = 2;
    uint32_t DWordLength = 6;
    uint32_t _3DCommandSubOpcode = 5;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t SurfacePitch = 0;
    bool ControlSurfaceEnable = false;
    bool DepthBufferCompressionEnable = false;
    bool HierarchicalDepthBufferEnable = false;
    bool CornerTexelMode = false;
    uint32_t SurfaceFormat = 0;
    bool NullPageCoherencyEnable = false;
    bool DepthWriteEnable = false;
    uint32_t SurfaceType = 0;
    uint64_t SurfaceBaseAddress = 0;
    uint32_t Width = 0;
    uint32_t Height = 0;
    uint32_t MOCS = 0;
    uint32_t MinimumArrayElement = 0;
    uint32_t Depth = 0;
    uint32_t MipTailStartLOD = 0;
    uint32_t TiledResourceMode = 0;
    uint32_t SurfaceQPitch = 0;
    uint32_t LOD = 0;
    uint32_t RenderTargetViewExtent = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(SurfacePitch, 0, 17));
        dw[1] |= uint32_t(detail::u(ControlSurfaceEnable, 19, 19));
        dw[1] |= uint32_t(detail::u(DepthBufferCompressionEnable, 21, 21));
        dw[1] |= uint32_t(detail::u(HierarchicalDepthBufferEnable, 22, 22));
        dw[1] |= uint32_t(detail::u(CornerTexelMode, 23, 23));
        dw[1] |= uint32_t(detail::u(SurfaceFormat, 24, 26));
        dw[1] |= uint32_t(detail::u(NullPageCoherencyEnable, 27, 27));
        dw[1] |= uint32_t(detail::u(DepthWriteEnable, 28, 28));
        dw[1] |= uint32_t(detail::u(SurfaceType, 29, 31));
        detail::put2(dw + 2, detail::a(SurfaceBaseAddress, 0, 63));
        dw[4] |= uint32_t(detail::u(Width, 1, 14));
        dw[4] |= uint32_t(detail::u(Height, 17, 30));
        dw[5] |= uint32_t(detail::u(MOCS, 0, 6));
        dw[5] |= uint32_t(detail::u(MinimumArrayElement, 8, 18));
        dw[5] |= uint32_t(detail::u(Depth, 20, 30));
        dw[6] |= uint32_t(detail::u(MipTailStartLOD, 26, 29));
        dw[6] |= uint32_t(detail::u(TiledResourceMode, 30, 31));
        dw[7] |= uint32_t(detail::u(SurfaceQPitch, 0, 14));
        dw[7] |= uint32_t(detail::u(LOD, 16, 19));
        dw[7] |= uint32_t(detail::u(RenderTargetViewExtent, 21, 31));
    }
};

// instruction 3DSTATE_STENCIL_BUFFER (gen120.xml)
struct T3DSTATE_STENCIL_BUFFER {
    static constexpr uint32_t kLength = 8;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t SURFTYPE_2D = 1;
    static constexpr uint32_t SURFTYPE_CUBE = 3;
    static constexpr uint32_t SURFTYPE_NULL = 7;
    static constexpr uint32_t NONE = 0;
    static constexpr uint32_t TILEYF = 1;
    static constexpr uint32_t TILEYS = 2;
    uint32_t DWordLength = 6;
    uint32_t _3DCommandSubOpcode = 6;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t SurfacePitch = 0;
    bool CornerTexelMode = false;
    bool ControlSurfaceEnable = false;
    bool StencilCompressionEnable = false;
    bool NullPageCoherencyEnable = false;
    bool StencilWriteEnable = false;
    uint32_t SurfaceType = 0;
    uint64_t SurfaceBaseAddress = 0;
    uint32_t Width = 0;
    uint32_t Height = 0;
    uint32_t MOCS = 0;
    uint32_t MinimumArrayElement = 0;
    uint32_t Depth = 0;
    uint32_t MipTailStartLOD = 0;
    uint32_t TiledMode = 0;
    uint32_t SurfaceQPitch = 0;
    uint32_t SurfLOD = 0;
    uint32_t RenderTargetViewExtent = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(SurfacePitch, 0, 16));
        dw[1] |= uint32_t(detail::u(CornerTexelMode, 23, 23));
        dw[1] |= uint32_t(detail::u(ControlSurfaceEnable, 24, 24));
        dw[1] |= uint32_t(detail::u(StencilCompressionEnable, 25, 25));
        dw[1] |= uint32_t(detail::u(NullPageCoherencyEnable, 27, 27));
        dw[1] |= uint32_t(detail::u(StencilWriteEnable, 28, 28));
        dw[1] |= uint32_t(detail::u(SurfaceType, 29, 31));
        detail::put2(dw + 2, detail::a(SurfaceBaseAddress, 0, 63));
        dw[4] |= uint32_t(detail::u(Width, 1, 14));
        dw[4] |= uint32_t(detail::u(Height, 17, 30));
        dw[5] |= uint32_t(detail::u(MOCS, 0, 6));
        dw[5] |= uint32_t(detail::u(MinimumArrayElement, 8, 18));
        dw[5] |= uint32_t(detail::u(Depth, 20, 30));
        dw[6] |= uint32_t(detail::u(MipTailStartLOD, 26, 29));
        dw[6] |= uint32_t(detail::u(TiledMode, 30, 31));
        dw[7] |= uint32_t(detail::u(SurfaceQPitch, 0, 14));
        dw[7] |= uint32_t(detail::u(SurfLOD, 16, 19));
        dw[7] |= uint32_t(detail::u(RenderTargetViewExtent, 21, 31));
    }
};

// instruction 3DSTATE_HIER_DEPTH_BUFFER (gen120.xml)
struct T3DSTATE_HIER_DEPTH_BUFFER {
    static constexpr uint32_t kLength = 5;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t NONE = 0;
    static constexpr uint32_t TILEYF = 1;
    static constexpr uint32_t TILEYS = 2;
    uint32_t DWordLength = 3;
    uint32_t _3DCommandSubOpcode = 7;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t SurfacePitch = 0;
    bool HierarchicalDepthBufferWriteThruEnable = false;
    uint32_t TiledMode = 0;
    uint32_t MOCS = 0;
    uint64_t SurfaceBaseAddress = 0;
    uint32_t SurfaceQPitch = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(SurfacePitch, 0, 16));
        dw[1] |= uint32_t(detail::u(HierarchicalDepthBufferWriteThruEnable, 20, 20));
        dw[1] |= uint32_t(detail::u(TiledMode, 22, 23));
        dw[1] |= uint32_t(detail::u(MOCS, 25, 31));
        detail::put2(dw + 2, detail::a(SurfaceBaseAddress, 0, 63));
        dw[4] |= uint32_t(detail::u(SurfaceQPitch, 0, 14));
    }
};

// instruction 3DSTATE_CLEAR_PARAMS (gen80.xml)
struct T3DSTATE_CLEAR_PARAMS {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 1;
    uint32_t _3DCommandSubOpcode = 4;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    float DepthClearValue = 0.0f;
    bool DepthClearValueValid = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::f(DepthClearValue, 0));
        dw[2] |= uint32_t(detail::u(DepthClearValueValid, 0, 0));
    }
};

// instruction 3DSTATE_VIEWPORT_STATE_POINTERS_CC (gen70.xml)
struct T3DSTATE_VIEWPORT_STATE_POINTERS_CC {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 35;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t CCViewportPointer = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(CCViewportPointer, 5, 31));
    }
};

// instruction 3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP (gen70.xml)
struct T3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 33;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t SFClipViewportPointer = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(SFClipViewportPointer, 6, 31));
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

// instruction 3DSTATE_DRAWING_RECTANGLE (gen75.xml)
struct T3DSTATE_DRAWING_RECTANGLE {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t Legacy = 0;
    static constexpr uint32_t Core0Enabled = 1;
    static constexpr uint32_t Core1Enabled = 2;
    uint32_t DWordLength = 2;
    uint32_t CoreModeSelect = 0;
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
        dw[0] |= uint32_t(detail::u(CoreModeSelect, 14, 15));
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

// instruction 3DSTATE_MULTISAMPLE (gen80.xml)
struct T3DSTATE_MULTISAMPLE {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t CENTER = 0;
    static constexpr uint32_t UL_CORNER = 1;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 13;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t NumberofMultisamples = 0;
    uint32_t PixelLocation = 0;
    bool PixelPositionOffsetEnable = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(NumberofMultisamples, 1, 3));
        dw[1] |= uint32_t(detail::u(PixelLocation, 4, 4));
        dw[1] |= uint32_t(detail::u(PixelPositionOffsetEnable, 5, 5));
    }
};

// instruction 3DSTATE_SAMPLE_MASK (gen80.xml)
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
        dw[1] |= uint32_t(detail::u(SampleMask, 0, 15));
    }
};

// instruction 3DSTATE_SAMPLE_PATTERN (gen90.xml)
struct T3DSTATE_SAMPLE_PATTERN {
    static constexpr uint32_t kLength = 9;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 7;
    uint32_t _3DCommandSubOpcode = 28;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    float _16xSample0YOffset = 0.0f;
    float _16xSample0XOffset = 0.0f;
    float _16xSample1YOffset = 0.0f;
    float _16xSample1XOffset = 0.0f;
    float _16xSample2YOffset = 0.0f;
    float _16xSample2XOffset = 0.0f;
    float _16xSample3YOffset = 0.0f;
    float _16xSample3XOffset = 0.0f;
    float _16xSample4YOffset = 0.0f;
    float _16xSample4XOffset = 0.0f;
    float _16xSample5YOffset = 0.0f;
    float _16xSample5XOffset = 0.0f;
    float _16xSample6YOffset = 0.0f;
    float _16xSample6XOffset = 0.0f;
    float _16xSample7YOffset = 0.0f;
    float _16xSample7XOffset = 0.0f;
    float _16xSample8YOffset = 0.0f;
    float _16xSample8XOffset = 0.0f;
    float _16xSample9YOffset = 0.0f;
    float _16xSample9XOffset = 0.0f;
    float _16xSample10YOffset = 0.0f;
    float _16xSample10XOffset = 0.0f;
    float _16xSample11YOffset = 0.0f;
    float _16xSample11XOffset = 0.0f;
    float _16xSample12YOffset = 0.0f;
    float _16xSample12XOffset = 0.0f;
    float _16xSample13YOffset = 0.0f;
    float _16xSample13XOffset = 0.0f;
    float _16xSample14YOffset = 0.0f;
    float _16xSample14XOffset = 0.0f;
    float _16xSample15YOffset = 0.0f;
    float _16xSample15XOffset = 0.0f;
    float _8xSample4YOffset = 0.0f;
    float _8xSample4XOffset = 0.0f;
    float _8xSample5YOffset = 0.0f;
    float _8xSample5XOffset = 0.0f;
    float _8xSample6YOffset = 0.0f;
    float _8xSample6XOffset = 0.0f;
    float _8xSample7YOffset = 0.0f;
    float _8xSample7XOffset = 0.0f;
    float _8xSample0YOffset = 0.0f;
    float _8xSample0XOffset = 0.0f;
    float _8xSample1YOffset = 0.0f;
    float _8xSample1XOffset = 0.0f;
    float _8xSample2YOffset = 0.0f;
    float _8xSample2XOffset = 0.0f;
    float _8xSample3YOffset = 0.0f;
    float _8xSample3XOffset = 0.0f;
    float _4xSample0YOffset = 0.0f;
    float _4xSample0XOffset = 0.0f;
    float _4xSample1YOffset = 0.0f;
    float _4xSample1XOffset = 0.0f;
    float _4xSample2YOffset = 0.0f;
    float _4xSample2XOffset = 0.0f;
    float _4xSample3YOffset = 0.0f;
    float _4xSample3XOffset = 0.0f;
    float _2xSample0YOffset = 0.0f;
    float _2xSample0XOffset = 0.0f;
    float _2xSample1YOffset = 0.0f;
    float _2xSample1XOffset = 0.0f;
    float _1xSample0YOffset = 0.0f;
    float _1xSample0XOffset = 0.0f;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::uf(_16xSample0YOffset, 0, 3, 4));
        dw[1] |= uint32_t(detail::uf(_16xSample0XOffset, 4, 7, 4));
        dw[1] |= uint32_t(detail::uf(_16xSample1YOffset, 8, 11, 4));
        dw[1] |= uint32_t(detail::uf(_16xSample1XOffset, 12, 15, 4));
        dw[1] |= uint32_t(detail::uf(_16xSample2YOffset, 16, 19, 4));
        dw[1] |= uint32_t(detail::uf(_16xSample2XOffset, 20, 23, 4));
        dw[1] |= uint32_t(detail::uf(_16xSample3YOffset, 24, 27, 4));
        dw[1] |= uint32_t(detail::uf(_16xSample3XOffset, 28, 31, 4));
        dw[2] |= uint32_t(detail::uf(_16xSample4YOffset, 0, 3, 4));
        dw[2] |= uint32_t(detail::uf(_16xSample4XOffset, 4, 7, 4));
        dw[2] |= uint32_t(detail::uf(_16xSample5YOffset, 8, 11, 4));
        dw[2] |= uint32_t(detail::uf(_16xSample5XOffset, 12, 15, 4));
        dw[2] |= uint32_t(detail::uf(_16xSample6YOffset, 16, 19, 4));
        dw[2] |= uint32_t(detail::uf(_16xSample6XOffset, 20, 23, 4));
        dw[2] |= uint32_t(detail::uf(_16xSample7YOffset, 24, 27, 4));
        dw[2] |= uint32_t(detail::uf(_16xSample7XOffset, 28, 31, 4));
        dw[3] |= uint32_t(detail::uf(_16xSample8YOffset, 0, 3, 4));
        dw[3] |= uint32_t(detail::uf(_16xSample8XOffset, 4, 7, 4));
        dw[3] |= uint32_t(detail::uf(_16xSample9YOffset, 8, 11, 4));
        dw[3] |= uint32_t(detail::uf(_16xSample9XOffset, 12, 15, 4));
        dw[3] |= uint32_t(detail::uf(_16xSample10YOffset, 16, 19, 4));
        dw[3] |= uint32_t(detail::uf(_16xSample10XOffset, 20, 23, 4));
        dw[3] |= uint32_t(detail::uf(_16xSample11YOffset, 24, 27, 4));
        dw[3] |= uint32_t(detail::uf(_16xSample11XOffset, 28, 31, 4));
        dw[4] |= uint32_t(detail::uf(_16xSample12YOffset, 0, 3, 4));
        dw[4] |= uint32_t(detail::uf(_16xSample12XOffset, 4, 7, 4));
        dw[4] |= uint32_t(detail::uf(_16xSample13YOffset, 8, 11, 4));
        dw[4] |= uint32_t(detail::uf(_16xSample13XOffset, 12, 15, 4));
        dw[4] |= uint32_t(detail::uf(_16xSample14YOffset, 16, 19, 4));
        dw[4] |= uint32_t(detail::uf(_16xSample14XOffset, 20, 23, 4));
        dw[4] |= uint32_t(detail::uf(_16xSample15YOffset, 24, 27, 4));
        dw[4] |= uint32_t(detail::uf(_16xSample15XOffset, 28, 31, 4));
        dw[5] |= uint32_t(detail::uf(_8xSample4YOffset, 0, 3, 4));
        dw[5] |= uint32_t(detail::uf(_8xSample4XOffset, 4, 7, 4));
        dw[5] |= uint32_t(detail::uf(_8xSample5YOffset, 8, 11, 4));
        dw[5] |= uint32_t(detail::uf(_8xSample5XOffset, 12, 15, 4));
        dw[5] |= uint32_t(detail::uf(_8xSample6YOffset, 16, 19, 4));
        dw[5] |= uint32_t(detail::uf(_8xSample6XOffset, 20, 23, 4));
        dw[5] |= uint32_t(detail::uf(_8xSample7YOffset, 24, 27, 4));
        dw[5] |= uint32_t(detail::uf(_8xSample7XOffset, 28, 31, 4));
        dw[6] |= uint32_t(detail::uf(_8xSample0YOffset, 0, 3, 4));
        dw[6] |= uint32_t(detail::uf(_8xSample0XOffset, 4, 7, 4));
        dw[6] |= uint32_t(detail::uf(_8xSample1YOffset, 8, 11, 4));
        dw[6] |= uint32_t(detail::uf(_8xSample1XOffset, 12, 15, 4));
        dw[6] |= uint32_t(detail::uf(_8xSample2YOffset, 16, 19, 4));
        dw[6] |= uint32_t(detail::uf(_8xSample2XOffset, 20, 23, 4));
        dw[6] |= uint32_t(detail::uf(_8xSample3YOffset, 24, 27, 4));
        dw[6] |= uint32_t(detail::uf(_8xSample3XOffset, 28, 31, 4));
        dw[7] |= uint32_t(detail::uf(_4xSample0YOffset, 0, 3, 4));
        dw[7] |= uint32_t(detail::uf(_4xSample0XOffset, 4, 7, 4));
        dw[7] |= uint32_t(detail::uf(_4xSample1YOffset, 8, 11, 4));
        dw[7] |= uint32_t(detail::uf(_4xSample1XOffset, 12, 15, 4));
        dw[7] |= uint32_t(detail::uf(_4xSample2YOffset, 16, 19, 4));
        dw[7] |= uint32_t(detail::uf(_4xSample2XOffset, 20, 23, 4));
        dw[7] |= uint32_t(detail::uf(_4xSample3YOffset, 24, 27, 4));
        dw[7] |= uint32_t(detail::uf(_4xSample3XOffset, 28, 31, 4));
        dw[8] |= uint32_t(detail::uf(_2xSample0YOffset, 0, 3, 4));
        dw[8] |= uint32_t(detail::uf(_2xSample0XOffset, 4, 7, 4));
        dw[8] |= uint32_t(detail::uf(_2xSample1YOffset, 8, 11, 4));
        dw[8] |= uint32_t(detail::uf(_2xSample1XOffset, 12, 15, 4));
        dw[8] |= uint32_t(detail::uf(_1xSample0YOffset, 16, 19, 4));
        dw[8] |= uint32_t(detail::uf(_1xSample0XOffset, 20, 23, 4));
    }
};

// instruction 3DSTATE_BINDING_TABLE_POINTERS_VS (gen70.xml)
struct T3DSTATE_BINDING_TABLE_POINTERS_VS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 38;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t PointertoVSBindingTable = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(PointertoVSBindingTable, 5, 15));
    }
};

// instruction 3DSTATE_BINDING_TABLE_POINTERS_HS (gen70.xml)
struct T3DSTATE_BINDING_TABLE_POINTERS_HS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 39;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t PointertoHSBindingTable = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(PointertoHSBindingTable, 5, 15));
    }
};

// instruction 3DSTATE_BINDING_TABLE_POINTERS_DS (gen70.xml)
struct T3DSTATE_BINDING_TABLE_POINTERS_DS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 40;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t PointertoDSBindingTable = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(PointertoDSBindingTable, 5, 15));
    }
};

// instruction 3DSTATE_BINDING_TABLE_POINTERS_GS (gen70.xml)
struct T3DSTATE_BINDING_TABLE_POINTERS_GS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 41;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t PointertoGSBindingTable = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(PointertoGSBindingTable, 5, 15));
    }
};

// instruction 3DSTATE_BINDING_TABLE_POINTERS_PS (gen70.xml)
struct T3DSTATE_BINDING_TABLE_POINTERS_PS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 42;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t PointertoPSBindingTable = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(PointertoPSBindingTable, 5, 15));
    }
};

// instruction 3DSTATE_SAMPLER_STATE_POINTERS_VS (gen70.xml)
struct T3DSTATE_SAMPLER_STATE_POINTERS_VS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 43;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t PointertoVSSamplerState = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(PointertoVSSamplerState, 5, 31));
    }
};

// instruction 3DSTATE_SAMPLER_STATE_POINTERS_HS (gen70.xml)
struct T3DSTATE_SAMPLER_STATE_POINTERS_HS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 44;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t PointertoHSSamplerState = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(PointertoHSSamplerState, 5, 31));
    }
};

// instruction 3DSTATE_SAMPLER_STATE_POINTERS_DS (gen70.xml)
struct T3DSTATE_SAMPLER_STATE_POINTERS_DS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 45;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t PointertoDSSamplerState = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(PointertoDSSamplerState, 5, 31));
    }
};

// instruction 3DSTATE_SAMPLER_STATE_POINTERS_GS (gen70.xml)
struct T3DSTATE_SAMPLER_STATE_POINTERS_GS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 46;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t PointertoGSSamplerState = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(PointertoGSSamplerState, 5, 31));
    }
};

// instruction 3DSTATE_SAMPLER_STATE_POINTERS_PS (gen70.xml)
struct T3DSTATE_SAMPLER_STATE_POINTERS_PS {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 47;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint64_t PointertoPSSamplerState = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::a(PointertoPSSamplerState, 5, 31));
    }
};

// struct 3DSTATE_CONSTANT_BODY (gen80.xml)
struct T3DSTATE_CONSTANT_BODY {
    static constexpr uint32_t kLength = 10;
    uint32_t ReadLength[4]{};
    uint64_t Buffer[4]{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(ReadLength[0], 0, 15));
        dw[0] |= uint32_t(detail::u(ReadLength[1], 16, 31));
        dw[1] |= uint32_t(detail::u(ReadLength[2], 0, 15));
        dw[1] |= uint32_t(detail::u(ReadLength[3], 16, 31));
        detail::put2(dw + 2, detail::a(Buffer[0], 5, 63));
        detail::put2(dw + 4, detail::a(Buffer[1], 5, 63));
        detail::put2(dw + 6, detail::a(Buffer[2], 5, 63));
        detail::put2(dw + 8, detail::a(Buffer[3], 5, 63));
    }
};

// instruction 3DSTATE_CONSTANT_VS (gen90.xml)
struct T3DSTATE_CONSTANT_VS {
    static constexpr uint32_t kLength = 11;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 9;
    uint32_t MOCS = 0;
    uint32_t _3DCommandSubOpcode = 21;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    T3DSTATE_CONSTANT_BODY ConstantBody{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        ConstantBody.pack(dw + 1);
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(MOCS, 8, 14));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction 3DSTATE_CONSTANT_HS (gen90.xml)
struct T3DSTATE_CONSTANT_HS {
    static constexpr uint32_t kLength = 11;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 9;
    uint32_t MOCS = 0;
    uint32_t _3DCommandSubOpcode = 25;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    T3DSTATE_CONSTANT_BODY ConstantBody{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        ConstantBody.pack(dw + 1);
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(MOCS, 8, 14));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction 3DSTATE_CONSTANT_DS (gen90.xml)
struct T3DSTATE_CONSTANT_DS {
    static constexpr uint32_t kLength = 11;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 9;
    uint32_t MOCS = 0;
    uint32_t _3DCommandSubOpcode = 26;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    T3DSTATE_CONSTANT_BODY ConstantBody{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        ConstantBody.pack(dw + 1);
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(MOCS, 8, 14));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction 3DSTATE_CONSTANT_GS (gen90.xml)
struct T3DSTATE_CONSTANT_GS {
    static constexpr uint32_t kLength = 11;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 9;
    uint32_t MOCS = 0;
    uint32_t _3DCommandSubOpcode = 22;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    T3DSTATE_CONSTANT_BODY ConstantBody{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        ConstantBody.pack(dw + 1);
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(MOCS, 8, 14));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// instruction 3DSTATE_CONSTANT_PS (gen110.xml)
struct T3DSTATE_CONSTANT_PS {
    static constexpr uint32_t kLength = 11;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 9;
    uint32_t MOCS = 0;
    uint32_t DisableGatheratSetShaderHint = 0;
    uint32_t _3DCommandSubOpcode = 23;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    T3DSTATE_CONSTANT_BODY ConstantBody{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        ConstantBody.pack(dw + 1);
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(MOCS, 8, 14));
        dw[0] |= uint32_t(detail::u(DisableGatheratSetShaderHint, 15, 15));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
    }
};

// struct 3DSTATE_CONSTANT_ALL_DATA (gen120.xml)
struct T3DSTATE_CONSTANT_ALL_DATA {
    static constexpr uint32_t kLength = 2;
    uint32_t ConstantBufferReadLength = 0;
    uint64_t PointerToConstantBuffer = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(ConstantBufferReadLength, 0, 4));
        detail::put2(dw + 0, detail::a(PointerToConstantBuffer, 5, 63));
    }
};

// instruction 3DSTATE_CONSTANT_ALL (gen120.xml)
struct T3DSTATE_CONSTANT_ALL {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t ShaderUpdateEnable = 0;
    bool VertexShaderUpdateEnable = false;
    bool HullShaderUpdateEnable = false;
    bool DomainShaderUpdateEnable = false;
    bool GeometryShaderUpdateEnable = false;
    bool PixelShaderUpdateEnable = false;
    uint32_t _3DCommandSubOpcode = 109;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t MOCS = 0;
    uint32_t PointerBufferMask = 0;
    bool UpdateMode = false;
    // variable length: 64-bit elements from dword 2 bit 0, appended by the caller:
    //   Constant Body (bits 0..63, 3DSTATE_CONSTANT_ALL_DATA)
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(ShaderUpdateEnable, 8, 12));
        dw[0] |= uint32_t(detail::u(VertexShaderUpdateEnable, 8, 8));
        dw[0] |= uint32_t(detail::u(HullShaderUpdateEnable, 9, 9));
        dw[0] |= uint32_t(detail::u(DomainShaderUpdateEnable, 10, 10));
        dw[0] |= uint32_t(detail::u(GeometryShaderUpdateEnable, 11, 11));
        dw[0] |= uint32_t(detail::u(PixelShaderUpdateEnable, 12, 12));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(MOCS, 0, 6));
        dw[1] |= uint32_t(detail::u(PointerBufferMask, 16, 19));
        dw[1] |= uint32_t(detail::u(UpdateMode, 31, 31));
    }
};

// instruction 3DSTATE_PRIMITIVE_REPLICATION (gen120.xml)
struct T3DSTATE_PRIMITIVE_REPLICATION {
    static constexpr uint32_t kLength = 6;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 4;
    uint32_t _3DCommandSubOpcode = 108;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t ReplicationCount = 0;
    uint32_t ReplicaMask = 0;
    uint32_t ViewportOffset[16]{};
    uint32_t RTAIOffset[16]{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(ReplicationCount, 0, 3));
        dw[1] |= uint32_t(detail::u(ReplicaMask, 16, 31));
        dw[2] |= uint32_t(detail::u(ViewportOffset[0], 0, 3));
        dw[2] |= uint32_t(detail::u(ViewportOffset[1], 4, 7));
        dw[2] |= uint32_t(detail::u(ViewportOffset[2], 8, 11));
        dw[2] |= uint32_t(detail::u(ViewportOffset[3], 12, 15));
        dw[2] |= uint32_t(detail::u(ViewportOffset[4], 16, 19));
        dw[2] |= uint32_t(detail::u(ViewportOffset[5], 20, 23));
        dw[2] |= uint32_t(detail::u(ViewportOffset[6], 24, 27));
        dw[2] |= uint32_t(detail::u(ViewportOffset[7], 28, 31));
        dw[3] |= uint32_t(detail::u(ViewportOffset[8], 0, 3));
        dw[3] |= uint32_t(detail::u(ViewportOffset[9], 4, 7));
        dw[3] |= uint32_t(detail::u(ViewportOffset[10], 8, 11));
        dw[3] |= uint32_t(detail::u(ViewportOffset[11], 12, 15));
        dw[3] |= uint32_t(detail::u(ViewportOffset[12], 16, 19));
        dw[3] |= uint32_t(detail::u(ViewportOffset[13], 20, 23));
        dw[3] |= uint32_t(detail::u(ViewportOffset[14], 24, 27));
        dw[3] |= uint32_t(detail::u(ViewportOffset[15], 28, 31));
        dw[4] |= uint32_t(detail::u(RTAIOffset[0], 0, 3));
        dw[4] |= uint32_t(detail::u(RTAIOffset[1], 4, 7));
        dw[4] |= uint32_t(detail::u(RTAIOffset[2], 8, 11));
        dw[4] |= uint32_t(detail::u(RTAIOffset[3], 12, 15));
        dw[4] |= uint32_t(detail::u(RTAIOffset[4], 16, 19));
        dw[4] |= uint32_t(detail::u(RTAIOffset[5], 20, 23));
        dw[4] |= uint32_t(detail::u(RTAIOffset[6], 24, 27));
        dw[4] |= uint32_t(detail::u(RTAIOffset[7], 28, 31));
        dw[5] |= uint32_t(detail::u(RTAIOffset[8], 0, 3));
        dw[5] |= uint32_t(detail::u(RTAIOffset[9], 4, 7));
        dw[5] |= uint32_t(detail::u(RTAIOffset[10], 8, 11));
        dw[5] |= uint32_t(detail::u(RTAIOffset[11], 12, 15));
        dw[5] |= uint32_t(detail::u(RTAIOffset[12], 16, 19));
        dw[5] |= uint32_t(detail::u(RTAIOffset[13], 20, 23));
        dw[5] |= uint32_t(detail::u(RTAIOffset[14], 24, 27));
        dw[5] |= uint32_t(detail::u(RTAIOffset[15], 28, 31));
    }
};

// instruction 3DSTATE_AA_LINE_PARAMETERS (gen80.xml)
struct T3DSTATE_AA_LINE_PARAMETERS {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 1;
    uint32_t _3DCommandSubOpcode = 10;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    float AACoverageSlope = 0.0f;
    float AAPointCoverageSlope = 0.0f;
    float AACoverageBias = 0.0f;
    float AAPointCoverageBias = 0.0f;
    float AACoverageEndCapSlope = 0.0f;
    float AAPointCoverageEndCapSlope = 0.0f;
    float AACoverageEndCapBias = 0.0f;
    float AAPointCoverageEndCapBias = 0.0f;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::uf(AACoverageSlope, 0, 7, 8));
        dw[1] |= uint32_t(detail::uf(AAPointCoverageSlope, 8, 15, 8));
        dw[1] |= uint32_t(detail::uf(AACoverageBias, 16, 23, 8));
        dw[1] |= uint32_t(detail::uf(AAPointCoverageBias, 24, 31, 8));
        dw[2] |= uint32_t(detail::uf(AACoverageEndCapSlope, 0, 7, 8));
        dw[2] |= uint32_t(detail::uf(AAPointCoverageEndCapSlope, 8, 15, 8));
        dw[2] |= uint32_t(detail::uf(AACoverageEndCapBias, 16, 23, 8));
        dw[2] |= uint32_t(detail::uf(AAPointCoverageEndCapBias, 24, 31, 8));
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

// instruction 3DSTATE_LINE_STIPPLE (gen70.xml)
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
        dw[2] |= uint32_t(detail::uf(LineStippleInverseRepeatCount, 15, 31, 16));
    }
};

// instruction 3DSTATE_WM_CHROMAKEY (gen80.xml)
struct T3DSTATE_WM_CHROMAKEY {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 76;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    bool ChromaKeyKillEnable = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(ChromaKeyKillEnable, 31, 31));
    }
};

// instruction 3DSTATE_SO_BUFFER (gen80.xml)
struct T3DSTATE_SO_BUFFER {
    static constexpr uint32_t kLength = 8;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 6;
    uint32_t _3DCommandSubOpcode = 24;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    bool StreamOutputBufferOffsetAddressEnable = false;
    bool StreamOffsetWriteEnable = false;
    uint32_t MOCS = 0;
    uint32_t SOBufferIndex = 0;
    bool SOBufferEnable = false;
    uint64_t SurfaceBaseAddress = 0;
    uint32_t SurfaceSize = 0;
    uint64_t StreamOutputBufferOffsetAddress = 0;
    uint32_t StreamOffset = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(StreamOutputBufferOffsetAddressEnable, 20, 20));
        dw[1] |= uint32_t(detail::u(StreamOffsetWriteEnable, 21, 21));
        dw[1] |= uint32_t(detail::u(MOCS, 22, 28));
        dw[1] |= uint32_t(detail::u(SOBufferIndex, 29, 30));
        dw[1] |= uint32_t(detail::u(SOBufferEnable, 31, 31));
        detail::put2(dw + 2, detail::a(SurfaceBaseAddress, 2, 47));
        dw[4] |= uint32_t(detail::u(SurfaceSize, 0, 29));
        detail::put2(dw + 5, detail::a(StreamOutputBufferOffsetAddress, 2, 47));
        dw[7] |= uint32_t(detail::u(StreamOffset, 0, 31));
    }
};

// struct SO_DECL (gen70.xml)
struct SO_DECL {
    static constexpr uint32_t kLength = 1;
    uint32_t ComponentMask = 0;
    uint32_t RegisterIndex = 0;
    bool HoleFlag = false;
    uint32_t OutputBufferSlot = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(ComponentMask, 0, 3));
        dw[0] |= uint32_t(detail::u(RegisterIndex, 4, 9));
        dw[0] |= uint32_t(detail::u(HoleFlag, 11, 11));
        dw[0] |= uint32_t(detail::u(OutputBufferSlot, 12, 13));
    }
};

// struct SO_DECL_ENTRY (gen70.xml)
struct SO_DECL_ENTRY {
    static constexpr uint32_t kLength = 2;
    SO_DECL Stream0Decl{};
    SO_DECL Stream1Decl{};
    SO_DECL Stream2Decl{};
    SO_DECL Stream3Decl{};
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::st(Stream0Decl, 0, 15));
        dw[0] |= uint32_t(detail::st(Stream1Decl, 16, 31));
        dw[1] |= uint32_t(detail::st(Stream2Decl, 0, 15));
        dw[1] |= uint32_t(detail::st(Stream3Decl, 16, 31));
    }
};

// instruction 3DSTATE_SO_DECL_LIST (gen70.xml)
struct T3DSTATE_SO_DECL_LIST {
    static constexpr uint32_t kLength = 3;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t _3DCommandSubOpcode = 23;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t StreamtoBufferSelects0 = 0;
    uint32_t StreamtoBufferSelects1 = 0;
    uint32_t StreamtoBufferSelects2 = 0;
    uint32_t StreamtoBufferSelects3 = 0;
    uint32_t NumEntries0 = 0;
    uint32_t NumEntries1 = 0;
    uint32_t NumEntries2 = 0;
    uint32_t NumEntries3 = 0;
    // variable length: 64-bit elements from dword 3 bit 0, appended by the caller:
    //   Entry (bits 0..63, SO_DECL_ENTRY)
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 8));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(StreamtoBufferSelects0, 0, 3));
        dw[1] |= uint32_t(detail::u(StreamtoBufferSelects1, 4, 7));
        dw[1] |= uint32_t(detail::u(StreamtoBufferSelects2, 8, 11));
        dw[1] |= uint32_t(detail::u(StreamtoBufferSelects3, 12, 15));
        dw[2] |= uint32_t(detail::u(NumEntries0, 0, 7));
        dw[2] |= uint32_t(detail::u(NumEntries1, 8, 15));
        dw[2] |= uint32_t(detail::u(NumEntries2, 16, 23));
        dw[2] |= uint32_t(detail::u(NumEntries3, 24, 31));
    }
};

// instruction 3DSTATE_DEPTH_BOUNDS (gen120.xml)
struct T3DSTATE_DEPTH_BOUNDS {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    uint32_t Length = 2;
    bool DepthBoundsTestValueModifyDisable = false;
    bool DepthBoundsTestEnableModifyDisable = false;
    uint32_t _3DSTATECommandSubOpcode = 113;
    uint32_t _3DCommandOpcode = 0;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t DepthBoundsTestEnable = 0;
    float DepthBoundsTestMinValue = 0.0f;
    float DepthBoundsTestMaxValue = 0.0f;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(Length, 0, 7));
        dw[0] |= uint32_t(detail::u(DepthBoundsTestValueModifyDisable, 14, 14));
        dw[0] |= uint32_t(detail::u(DepthBoundsTestEnableModifyDisable, 15, 15));
        dw[0] |= uint32_t(detail::u(_3DSTATECommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(DepthBoundsTestEnable, 0, 0));
        dw[2] |= uint32_t(detail::f(DepthBoundsTestMinValue, 0));
        dw[3] |= uint32_t(detail::f(DepthBoundsTestMaxValue, 0));
    }
};

// instruction 3DSTATE_GATHER_POOL_ALLOC (gen80.xml)
struct T3DSTATE_GATHER_POOL_ALLOC {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 2;
    uint32_t _3DCommandSubOpcode = 26;
    uint32_t _3DCommandOpcode = 1;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t MOCS = 0;
    bool GatherPoolEnable = false;
    uint64_t GatherPoolBaseAddress = 0;
    uint32_t GatherPoolBufferSize = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(MOCS, 0, 6));
        dw[1] |= uint32_t(detail::u(GatherPoolEnable, 11, 11));
        detail::put2(dw + 1, detail::a(GatherPoolBaseAddress, 12, 63));
        dw[3] |= uint32_t(detail::u(GatherPoolBufferSize, 12, 31));
    }
};

// instruction 3DPRIMITIVE (gen120.xml)
struct T3DPRIMITIVE {
    static constexpr uint32_t kLength = 7;
    // fields extend beyond kLength: pack(dw, n) writes n (kLength..kMaxLength) dwords, the
    // parts beyond n are dropped; set DWordLength = n - kBias
    static constexpr uint32_t kMaxLength = 10;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t SEQUENTIAL = 0;
    static constexpr uint32_t RANDOM = 1;
    uint32_t DWordLength = 5;
    bool PredicateEnable = false;
    bool UAVCoherencyRequired = false;
    bool IndirectParameterEnable = false;
    bool ExtendedParametersPresent = false;
    uint32_t _3DCommandSubOpcode = 0;
    uint32_t _3DCommandOpcode = 3;
    uint32_t CommandSubType = 3;
    uint32_t CommandType = 3;
    uint32_t PrimitiveTopologyType = 0;
    uint32_t VertexAccessType = 0;
    bool EndOffsetEnable = false;
    uint32_t VertexCountPerInstance = 0;
    uint32_t StartVertexLocation = 0;
    uint32_t InstanceCount = 0;
    uint32_t StartInstanceLocation = 0;
    int32_t BaseVertexLocation = 0;
    uint32_t ExtendedParameter0 = 0;
    uint32_t ExtendedParameter1 = 0;
    uint32_t ExtendedParameter2 = 0;
    void pack(uint32_t* dw, uint32_t n = kLength) const {
        for (uint32_t i = 0; i < n; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(PredicateEnable, 8, 8));
        dw[0] |= uint32_t(detail::u(UAVCoherencyRequired, 9, 9));
        dw[0] |= uint32_t(detail::u(IndirectParameterEnable, 10, 10));
        dw[0] |= uint32_t(detail::u(ExtendedParametersPresent, 11, 11));
        dw[0] |= uint32_t(detail::u(_3DCommandSubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(_3DCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(CommandSubType, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(PrimitiveTopologyType, 0, 5));
        dw[1] |= uint32_t(detail::u(VertexAccessType, 8, 8));
        dw[1] |= uint32_t(detail::u(EndOffsetEnable, 9, 9));
        dw[2] |= uint32_t(detail::u(VertexCountPerInstance, 0, 31));
        dw[3] |= uint32_t(detail::u(StartVertexLocation, 0, 31));
        dw[4] |= uint32_t(detail::u(InstanceCount, 0, 31));
        dw[5] |= uint32_t(detail::u(StartInstanceLocation, 0, 31));
        dw[6] |= uint32_t(detail::i(BaseVertexLocation, 0, 31));
        if (n > 7) dw[7] |= uint32_t(detail::u(ExtendedParameter0, 0, 31));
        if (n > 8) dw[8] |= uint32_t(detail::u(ExtendedParameter1, 0, 31));
        if (n > 9) dw[9] |= uint32_t(detail::u(ExtendedParameter2, 0, 31));
    }
};

// instruction MEDIA_VFE_STATE (gen110.xml)
struct MEDIA_VFE_STATE {
    static constexpr uint32_t kLength = 9;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t ColorLSB = 1;
    static constexpr uint32_t LeastLoaded = 0;
    uint32_t DWordLength = 7;
    uint32_t SubOpcode = 0;
    uint32_t MediaCommandOpcode = 0;
    uint32_t Pipeline = 2;
    uint32_t CommandType = 3;
    uint32_t PerThreadScratchSpace = 0;
    uint32_t StackSize = 0;
    uint64_t ScratchSpaceBasePointer = 0;
    uint32_t DispatchLoadBalance = 0;
    uint32_t NumberofURBEntries = 0;
    uint32_t MaximumNumberofThreads = 0;
    uint32_t MaximumNumberofDualSubslices = 0;
    uint32_t CURBEAllocationSize = 0;
    uint32_t URBEntryAllocationSize = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 15));
        dw[0] |= uint32_t(detail::u(SubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(MediaCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(Pipeline, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(PerThreadScratchSpace, 0, 3));
        dw[1] |= uint32_t(detail::u(StackSize, 4, 7));
        detail::put2(dw + 1, detail::a(ScratchSpaceBasePointer, 10, 47));
        dw[3] |= uint32_t(detail::u(DispatchLoadBalance, 2, 2));
        dw[3] |= uint32_t(detail::u(NumberofURBEntries, 8, 15));
        dw[3] |= uint32_t(detail::u(MaximumNumberofThreads, 16, 31));
        dw[4] |= uint32_t(detail::u(MaximumNumberofDualSubslices, 0, 7));
        dw[5] |= uint32_t(detail::u(CURBEAllocationSize, 0, 15));
        dw[5] |= uint32_t(detail::u(URBEntryAllocationSize, 16, 31));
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

// instruction MEDIA_STATE_FLUSH (gen110.xml)
struct MEDIA_STATE_FLUSH {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kBias = 2;
    uint32_t DWordLength = 0;
    uint32_t SubOpcode = 4;
    uint32_t MediaCommandOpcode = 0;
    uint32_t Pipeline = 2;
    uint32_t CommandType = 3;
    uint32_t InterfaceDescriptorOffset = 0;
    bool FlushtoGO = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 15));
        dw[0] |= uint32_t(detail::u(SubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(MediaCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(Pipeline, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(InterfaceDescriptorOffset, 0, 5));
        dw[1] |= uint32_t(detail::u(FlushtoGO, 7, 7));
    }
};

// instruction GPGPU_WALKER (gen80.xml)
struct GPGPU_WALKER {
    static constexpr uint32_t kLength = 15;
    static constexpr uint32_t kBias = 2;
    static constexpr uint32_t SIMD8 = 0;
    static constexpr uint32_t SIMD16 = 1;
    static constexpr uint32_t SIMD32 = 2;
    uint32_t DWordLength = 13;
    bool PredicateEnable = false;
    bool IndirectParameterEnable = false;
    uint32_t SubOpcode = 5;
    uint32_t MediaCommandOpcode = 1;
    uint32_t Pipeline = 2;
    uint32_t CommandType = 3;
    uint32_t InterfaceDescriptorOffset = 0;
    uint32_t IndirectDataLength = 0;
    uint64_t IndirectDataStartAddress = 0;
    uint32_t ThreadWidthCounterMaximum = 0;
    uint32_t ThreadHeightCounterMaximum = 0;
    uint32_t ThreadDepthCounterMaximum = 0;
    uint32_t SIMDSize = 0;
    uint32_t ThreadGroupIDStartingX = 0;
    uint32_t ThreadGroupIDXDimension = 0;
    uint32_t ThreadGroupIDStartingY = 0;
    uint32_t ThreadGroupIDYDimension = 0;
    uint32_t ThreadGroupIDStartingResumeZ = 0;
    uint32_t ThreadGroupIDZDimension = 0;
    uint32_t RightExecutionMask = 0;
    uint32_t BottomExecutionMask = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DWordLength, 0, 7));
        dw[0] |= uint32_t(detail::u(PredicateEnable, 8, 8));
        dw[0] |= uint32_t(detail::u(IndirectParameterEnable, 10, 10));
        dw[0] |= uint32_t(detail::u(SubOpcode, 16, 23));
        dw[0] |= uint32_t(detail::u(MediaCommandOpcode, 24, 26));
        dw[0] |= uint32_t(detail::u(Pipeline, 27, 28));
        dw[0] |= uint32_t(detail::u(CommandType, 29, 31));
        dw[1] |= uint32_t(detail::u(InterfaceDescriptorOffset, 0, 5));
        dw[2] |= uint32_t(detail::u(IndirectDataLength, 0, 16));
        dw[3] |= uint32_t(detail::a(IndirectDataStartAddress, 6, 31));
        dw[4] |= uint32_t(detail::u(ThreadWidthCounterMaximum, 0, 5));
        dw[4] |= uint32_t(detail::u(ThreadHeightCounterMaximum, 8, 13));
        dw[4] |= uint32_t(detail::u(ThreadDepthCounterMaximum, 16, 21));
        dw[4] |= uint32_t(detail::u(SIMDSize, 30, 31));
        dw[5] |= uint32_t(detail::u(ThreadGroupIDStartingX, 0, 31));
        dw[7] |= uint32_t(detail::u(ThreadGroupIDXDimension, 0, 31));
        dw[8] |= uint32_t(detail::u(ThreadGroupIDStartingY, 0, 31));
        dw[10] |= uint32_t(detail::u(ThreadGroupIDYDimension, 0, 31));
        dw[11] |= uint32_t(detail::u(ThreadGroupIDStartingResumeZ, 0, 31));
        dw[12] |= uint32_t(detail::u(ThreadGroupIDZDimension, 0, 31));
        dw[13] |= uint32_t(detail::u(RightExecutionMask, 0, 31));
        dw[14] |= uint32_t(detail::u(BottomExecutionMask, 0, 31));
    }
};

// struct RENDER_SURFACE_STATE (gen120.xml)
struct RENDER_SURFACE_STATE {
    static constexpr uint32_t kLength = 16;
    static constexpr uint32_t NORMAL_MODE = 0;
    static constexpr uint32_t PROGRESSIVE_FRAME = 2;
    static constexpr uint32_t INTERLACED_FRAME = 3;
    static constexpr uint32_t WriteOnlyCache = 0;
    static constexpr uint32_t ReadWriteCache = 1;
    static constexpr uint32_t LINEAR = 0;
    static constexpr uint32_t XMAJOR = 2;
    static constexpr uint32_t YMAJOR = 3;
    static constexpr uint32_t HALIGN_4 = 1;
    static constexpr uint32_t HALIGN_8 = 2;
    static constexpr uint32_t HALIGN_16 = 3;
    static constexpr uint32_t VALIGN_4 = 1;
    static constexpr uint32_t VALIGN_8 = 2;
    static constexpr uint32_t VALIGN_16 = 3;
    static constexpr uint32_t SURFTYPE_1D = 0;
    static constexpr uint32_t SURFTYPE_2D = 1;
    static constexpr uint32_t SURFTYPE_3D = 2;
    static constexpr uint32_t SURFTYPE_CUBE = 3;
    static constexpr uint32_t SURFTYPE_BUFFER = 4;
    static constexpr uint32_t SURFTYPE_STRBUF = 5;
    static constexpr uint32_t SURFTYPE_NULL = 7;
    static constexpr uint32_t Gfx9 = 0;
    static constexpr uint32_t Gfx10 = 1;
    static constexpr uint32_t MULTISAMPLECOUNT_1 = 0;
    static constexpr uint32_t MULTISAMPLECOUNT_2 = 1;
    static constexpr uint32_t MULTISAMPLECOUNT_4 = 2;
    static constexpr uint32_t MULTISAMPLECOUNT_8 = 3;
    static constexpr uint32_t MULTISAMPLECOUNT_16 = 4;
    static constexpr uint32_t MSFMT_MSS = 0;
    static constexpr uint32_t MSFMT_DEPTH_STENCIL = 1;
    static constexpr uint32_t _0DEG = 0;
    static constexpr uint32_t _90DEG = 1;
    static constexpr uint32_t _180DEG = 2;
    static constexpr uint32_t _270DEG = 3;
    static constexpr uint32_t GPUcoherent = 0;
    static constexpr uint32_t IAcoherent = 1;
    static constexpr uint32_t NONE = 0;
    static constexpr uint32_t _4KB = 1;
    static constexpr uint32_t _64KB = 2;
    static constexpr uint32_t TILEYF = 1;
    static constexpr uint32_t TILEYS = 2;
    static constexpr uint32_t AUX_NONE = 0;
    static constexpr uint32_t AUX_CCS_D = 1;
    static constexpr uint32_t AUX_APPEND = 2;
    static constexpr uint32_t AUX_MCS_LCE = 4;
    static constexpr uint32_t AUX_CCS_E = 5;
    static constexpr uint32_t Horizontal = 0;
    bool CubeFaceEnablePositiveZ = false;
    bool CubeFaceEnableNegativeZ = false;
    bool CubeFaceEnablePositiveY = false;
    bool CubeFaceEnableNegativeY = false;
    bool CubeFaceEnablePositiveX = false;
    bool CubeFaceEnableNegativeX = false;
    uint32_t MediaBoundaryPixelMode = 0;
    uint32_t RenderCacheReadWriteMode = 0;
    bool SamplerL2BypassModeDisable = false;
    uint32_t VerticalLineStrideOffset = 0;
    uint32_t VerticalLineStride = 0;
    uint32_t TileMode = 0;
    uint32_t SurfaceHorizontalAlignment = 0;
    uint32_t SurfaceVerticalAlignment = 0;
    uint32_t SurfaceFormat = 0;
    bool SurfaceArray = false;
    uint32_t SurfaceType = 0;
    uint32_t SurfaceQPitch = 0;
    bool SampleTapDiscardDisable = false;
    bool DoubleFetchDisable = false;
    uint32_t CornerTexelMode = 0;
    float BaseMipLevel = 0.0f;
    uint32_t MOCS = 0;
    bool EnableUnormPathInColorPipe = false;
    uint32_t Width = 0;
    uint32_t Height = 0;
    bool DepthStencilResource = false;
    uint32_t SurfacePitch = 0;
    uint32_t NullProbingEnable = 0;
    uint32_t StandardTilingModeExtensions = 0;
    uint32_t TileAddressMappingMode = 0;
    uint32_t Depth = 0;
    uint32_t MultisamplePositionPaletteIndex = 0;
    uint32_t NumberofMultisamples = 0;
    uint32_t MultisampledSurfaceStorageFormat = 0;
    uint32_t RenderTargetViewExtent = 0;
    uint32_t MinimumArrayElement = 0;
    uint32_t RenderTargetAndSampleUnormRotation = 0;
    bool DecompressInL3 = false;
    uint32_t MIPCountLOD = 0;
    uint32_t SurfaceMinLOD = 0;
    uint32_t MipTailStartLOD = 0;
    uint32_t CoherencyType = 0;
    uint32_t TiledResourceMode = 0;
    bool EWADisableForCube = false;
    uint32_t YOffset = 0;
    uint32_t XOffset = 0;
    uint32_t AuxiliarySurfaceMode = 0;
    uint32_t YOffsetforUorUVPlane = 0;
    uint32_t AuxiliarySurfacePitch = 0;
    bool YUVInterpolationEnable = false;
    uint32_t AuxiliarySurfaceQPitch = 0;
    uint32_t XOffsetforUorUVPlane = 0;
    uint32_t HalfPitchforChroma = 0;
    bool SeparateUVPlaneEnable = false;
    float ResourceMinLOD = 0.0f;
    uint32_t ShaderChannelSelectAlpha = 0;
    uint32_t ShaderChannelSelectBlue = 0;
    uint32_t ShaderChannelSelectGreen = 0;
    uint32_t ShaderChannelSelectRed = 0;
    bool MemoryCompressionEnable = false;
    uint32_t MemoryCompressionMode = 0;
    uint64_t SurfaceBaseAddress = 0;
    bool ClearValueAddressEnable = false;
    uint32_t CachingExpandedFormats = 0;
    uint64_t AuxiliarySurfaceBaseAddress = 0;
    uint64_t ClearValueAddress = 0;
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
        dw[0] |= uint32_t(detail::u(SamplerL2BypassModeDisable, 9, 9));
        dw[0] |= uint32_t(detail::u(VerticalLineStrideOffset, 10, 10));
        dw[0] |= uint32_t(detail::u(VerticalLineStride, 11, 11));
        dw[0] |= uint32_t(detail::u(TileMode, 12, 13));
        dw[0] |= uint32_t(detail::u(SurfaceHorizontalAlignment, 14, 15));
        dw[0] |= uint32_t(detail::u(SurfaceVerticalAlignment, 16, 17));
        dw[0] |= uint32_t(detail::u(SurfaceFormat, 18, 27));
        dw[0] |= uint32_t(detail::u(SurfaceArray, 28, 28));
        dw[0] |= uint32_t(detail::u(SurfaceType, 29, 31));
        dw[1] |= uint32_t(detail::u(SurfaceQPitch, 0, 14));
        dw[1] |= uint32_t(detail::u(SampleTapDiscardDisable, 15, 15));
        dw[1] |= uint32_t(detail::u(DoubleFetchDisable, 17, 17));
        dw[1] |= uint32_t(detail::u(CornerTexelMode, 18, 18));
        dw[1] |= uint32_t(detail::uf(BaseMipLevel, 19, 23, 1));
        dw[1] |= uint32_t(detail::u(MOCS, 24, 30));
        dw[1] |= uint32_t(detail::u(EnableUnormPathInColorPipe, 31, 31));
        dw[2] |= uint32_t(detail::u(Width, 0, 13));
        dw[2] |= uint32_t(detail::u(Height, 16, 29));
        dw[2] |= uint32_t(detail::u(DepthStencilResource, 31, 31));
        dw[3] |= uint32_t(detail::u(SurfacePitch, 0, 17));
        dw[3] |= uint32_t(detail::u(NullProbingEnable, 18, 18));
        dw[3] |= uint32_t(detail::u(StandardTilingModeExtensions, 19, 19));
        dw[3] |= uint32_t(detail::u(TileAddressMappingMode, 20, 20));
        dw[3] |= uint32_t(detail::u(Depth, 21, 31));
        dw[4] |= uint32_t(detail::u(MultisamplePositionPaletteIndex, 0, 2));
        dw[4] |= uint32_t(detail::u(NumberofMultisamples, 3, 5));
        dw[4] |= uint32_t(detail::u(MultisampledSurfaceStorageFormat, 6, 6));
        dw[4] |= uint32_t(detail::u(RenderTargetViewExtent, 7, 17));
        dw[4] |= uint32_t(detail::u(MinimumArrayElement, 18, 28));
        dw[4] |= uint32_t(detail::u(RenderTargetAndSampleUnormRotation, 29, 30));
        dw[4] |= uint32_t(detail::u(DecompressInL3, 31, 31));
        dw[5] |= uint32_t(detail::u(MIPCountLOD, 0, 3));
        dw[5] |= uint32_t(detail::u(SurfaceMinLOD, 4, 7));
        dw[5] |= uint32_t(detail::u(MipTailStartLOD, 8, 11));
        dw[5] |= uint32_t(detail::u(CoherencyType, 14, 14));
        dw[5] |= uint32_t(detail::u(TiledResourceMode, 18, 19));
        dw[5] |= uint32_t(detail::u(EWADisableForCube, 20, 20));
        dw[5] |= uint32_t(detail::u(YOffset, 21, 23));
        dw[5] |= uint32_t(detail::u(XOffset, 25, 31));
        dw[6] |= uint32_t(detail::u(AuxiliarySurfaceMode, 0, 2));
        dw[6] |= uint32_t(detail::u(YOffsetforUorUVPlane, 0, 13));
        dw[6] |= uint32_t(detail::u(AuxiliarySurfacePitch, 3, 11));
        dw[6] |= uint32_t(detail::u(YUVInterpolationEnable, 15, 15));
        dw[6] |= uint32_t(detail::u(AuxiliarySurfaceQPitch, 16, 30));
        dw[6] |= uint32_t(detail::u(XOffsetforUorUVPlane, 16, 29));
        dw[6] |= uint32_t(detail::u(HalfPitchforChroma, 30, 30));
        dw[6] |= uint32_t(detail::u(SeparateUVPlaneEnable, 31, 31));
        dw[7] |= uint32_t(detail::uf(ResourceMinLOD, 0, 11, 8));
        dw[7] |= uint32_t(detail::u(ShaderChannelSelectAlpha, 16, 18));
        dw[7] |= uint32_t(detail::u(ShaderChannelSelectBlue, 19, 21));
        dw[7] |= uint32_t(detail::u(ShaderChannelSelectGreen, 22, 24));
        dw[7] |= uint32_t(detail::u(ShaderChannelSelectRed, 25, 27));
        dw[7] |= uint32_t(detail::u(MemoryCompressionEnable, 30, 30));
        dw[7] |= uint32_t(detail::u(MemoryCompressionMode, 31, 31));
        detail::put2(dw + 8, detail::a(SurfaceBaseAddress, 0, 63));
        dw[10] |= uint32_t(detail::u(ClearValueAddressEnable, 10, 10));
        dw[10] |= uint32_t(detail::u(CachingExpandedFormats, 11, 11));
        detail::put2(dw + 10, detail::a(AuxiliarySurfaceBaseAddress, 12, 63));
        detail::put2(dw + 12, detail::a(ClearValueAddress, 6, 47));
    }
};

// struct SAMPLER_STATE (gen120.xml)
struct SAMPLER_STATE {
    static constexpr uint32_t kLength = 4;
    static constexpr uint32_t LEGACY = 0;
    static constexpr uint32_t EWAApproximation = 1;
    static constexpr uint32_t MAPFILTER_NEAREST = 0;
    static constexpr uint32_t MAPFILTER_LINEAR = 1;
    static constexpr uint32_t MAPFILTER_ANISOTROPIC = 2;
    static constexpr uint32_t MAPFILTER_MONO = 6;
    static constexpr uint32_t MIPFILTER_NONE = 0;
    static constexpr uint32_t MIPFILTER_NEAREST = 1;
    static constexpr uint32_t MIPFILTER_LINEAR = 3;
    static constexpr uint32_t CLAMP_MODE_NONE = 0;
    static constexpr uint32_t CLAMP_MODE_OGL = 2;
    static constexpr uint32_t DX10OGL = 0;
    static constexpr uint32_t DX9 = 1;
    static constexpr uint32_t PROGRAMMED = 0;
    static constexpr uint32_t OVERRIDE = 1;
    static constexpr uint32_t PREFILTEROP_ALWAYS = 0;
    static constexpr uint32_t PREFILTEROP_NEVER = 1;
    static constexpr uint32_t PREFILTEROP_LESS = 2;
    static constexpr uint32_t PREFILTEROP_EQUAL = 3;
    static constexpr uint32_t PREFILTEROP_LEQUAL = 4;
    static constexpr uint32_t PREFILTEROP_GREATER = 5;
    static constexpr uint32_t PREFILTEROP_NOTEQUAL = 6;
    static constexpr uint32_t PREFILTEROP_GEQUAL = 7;
    static constexpr uint32_t KEYFILTER_KILL_ON_ANY_MATCH = 0;
    static constexpr uint32_t KEYFILTER_REPLACE_BLACK = 1;
    static constexpr uint32_t MIPNONE = 0;
    static constexpr uint32_t MIPFILTER = 1;
    static constexpr uint32_t DECODE_EXT = 0;
    static constexpr uint32_t SKIP_DECODE_EXT = 1;
    static constexpr uint32_t FULL = 0;
    static constexpr uint32_t HIGH = 1;
    static constexpr uint32_t MED = 2;
    static constexpr uint32_t LOW = 3;
    static constexpr uint32_t RATIO21 = 0;
    static constexpr uint32_t RATIO41 = 1;
    static constexpr uint32_t RATIO61 = 2;
    static constexpr uint32_t RATIO81 = 3;
    static constexpr uint32_t RATIO101 = 4;
    static constexpr uint32_t RATIO121 = 5;
    static constexpr uint32_t RATIO141 = 6;
    static constexpr uint32_t RATIO161 = 7;
    static constexpr uint32_t STD_FILTER = 0;
    static constexpr uint32_t COMPARISON = 1;
    static constexpr uint32_t MINIMUM = 2;
    static constexpr uint32_t MAXIMUM = 3;
    uint32_t AnisotropicAlgorithm = 0;
    float TextureLODBias = 0.0f;
    uint32_t MinModeFilter = 0;
    uint32_t MagModeFilter = 0;
    uint32_t MipModeFilter = 0;
    uint32_t CoarseLODQualityMode = 0;
    uint32_t LODPreClampMode = 0;
    uint32_t TextureBorderColorMode = 0;
    bool CPSLODCompensationEnable = false;
    bool SamplerDisable = false;
    uint32_t CubeSurfaceControlMode = 0;
    uint32_t ShadowFunction = 0;
    uint32_t ChromaKeyMode = 0;
    uint32_t ChromaKeyIndex = 0;
    bool ChromaKeyEnable = false;
    float MaxLOD = 0.0f;
    float MinLOD = 0.0f;
    uint32_t LODClampMagnificationMode = 0;
    uint32_t SRGBDECODE = 0;
    uint32_t ReturnFilterWeightforNullTexels = 0;
    uint32_t ReturnFilterWeightforBorderTexels = 0;
    bool Forcegather4Behavior = false;
    uint64_t BorderColorPointer = 0;
    uint32_t TCZAddressControlMode = 0;
    uint32_t TCYAddressControlMode = 0;
    uint32_t TCXAddressControlMode = 0;
    bool ReductionTypeEnable = false;
    bool NonnormalizedCoordinateEnable = false;
    uint32_t TrilinearFilterQuality = 0;
    bool RAddressMinFilterRoundingEnable = false;
    bool RAddressMagFilterRoundingEnable = false;
    bool VAddressMinFilterRoundingEnable = false;
    bool VAddressMagFilterRoundingEnable = false;
    bool UAddressMinFilterRoundingEnable = false;
    bool UAddressMagFilterRoundingEnable = false;
    uint32_t MaximumAnisotropy = 0;
    uint32_t ReductionType = 0;
    bool AllowLowQualityLODCalculation = false;
    bool LowQualityFilter = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(AnisotropicAlgorithm, 0, 0));
        dw[0] |= uint32_t(detail::sf(TextureLODBias, 1, 13, 8));
        dw[0] |= uint32_t(detail::u(MinModeFilter, 14, 16));
        dw[0] |= uint32_t(detail::u(MagModeFilter, 17, 19));
        dw[0] |= uint32_t(detail::u(MipModeFilter, 20, 21));
        dw[0] |= uint32_t(detail::u(CoarseLODQualityMode, 22, 26));
        dw[0] |= uint32_t(detail::u(LODPreClampMode, 27, 28));
        dw[0] |= uint32_t(detail::u(TextureBorderColorMode, 29, 29));
        dw[0] |= uint32_t(detail::u(CPSLODCompensationEnable, 30, 30));
        dw[0] |= uint32_t(detail::u(SamplerDisable, 31, 31));
        dw[1] |= uint32_t(detail::u(CubeSurfaceControlMode, 0, 0));
        dw[1] |= uint32_t(detail::u(ShadowFunction, 1, 3));
        dw[1] |= uint32_t(detail::u(ChromaKeyMode, 4, 4));
        dw[1] |= uint32_t(detail::u(ChromaKeyIndex, 5, 6));
        dw[1] |= uint32_t(detail::u(ChromaKeyEnable, 7, 7));
        dw[1] |= uint32_t(detail::uf(MaxLOD, 8, 19, 8));
        dw[1] |= uint32_t(detail::uf(MinLOD, 20, 31, 8));
        dw[2] |= uint32_t(detail::u(LODClampMagnificationMode, 0, 0));
        dw[2] |= uint32_t(detail::u(SRGBDECODE, 1, 1));
        dw[2] |= uint32_t(detail::u(ReturnFilterWeightforNullTexels, 2, 2));
        dw[2] |= uint32_t(detail::u(ReturnFilterWeightforBorderTexels, 3, 3));
        dw[2] |= uint32_t(detail::u(Forcegather4Behavior, 5, 5));
        dw[2] |= uint32_t(detail::a(BorderColorPointer, 6, 31));
        dw[3] |= uint32_t(detail::u(TCZAddressControlMode, 0, 2));
        dw[3] |= uint32_t(detail::u(TCYAddressControlMode, 3, 5));
        dw[3] |= uint32_t(detail::u(TCXAddressControlMode, 6, 8));
        dw[3] |= uint32_t(detail::u(ReductionTypeEnable, 9, 9));
        dw[3] |= uint32_t(detail::u(NonnormalizedCoordinateEnable, 10, 10));
        dw[3] |= uint32_t(detail::u(TrilinearFilterQuality, 11, 12));
        dw[3] |= uint32_t(detail::u(RAddressMinFilterRoundingEnable, 13, 13));
        dw[3] |= uint32_t(detail::u(RAddressMagFilterRoundingEnable, 14, 14));
        dw[3] |= uint32_t(detail::u(VAddressMinFilterRoundingEnable, 15, 15));
        dw[3] |= uint32_t(detail::u(VAddressMagFilterRoundingEnable, 16, 16));
        dw[3] |= uint32_t(detail::u(UAddressMinFilterRoundingEnable, 17, 17));
        dw[3] |= uint32_t(detail::u(UAddressMagFilterRoundingEnable, 18, 18));
        dw[3] |= uint32_t(detail::u(MaximumAnisotropy, 19, 21));
        dw[3] |= uint32_t(detail::u(ReductionType, 22, 23));
        dw[3] |= uint32_t(detail::u(AllowLowQualityLODCalculation, 24, 24));
        dw[3] |= uint32_t(detail::u(LowQualityFilter, 26, 26));
    }
};

// struct SAMPLER_BORDER_COLOR_STATE (gen80.xml)
struct SAMPLER_BORDER_COLOR_STATE {
    static constexpr uint32_t kLength = 4;
    float BorderColorFloatRed = 0.0f;
    uint32_t BorderColor32bitRed = 0;
    float BorderColorFloatGreen = 0.0f;
    uint32_t BorderColor32bitGreen = 0;
    float BorderColorFloatBlue = 0.0f;
    uint32_t BorderColor32bitBlue = 0;
    float BorderColorFloatAlpha = 0.0f;
    uint32_t BorderColor32bitAlpha = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::f(BorderColorFloatRed, 0));
        dw[0] |= uint32_t(detail::u(BorderColor32bitRed, 0, 31));
        dw[1] |= uint32_t(detail::f(BorderColorFloatGreen, 0));
        dw[1] |= uint32_t(detail::u(BorderColor32bitGreen, 0, 31));
        dw[2] |= uint32_t(detail::f(BorderColorFloatBlue, 0));
        dw[2] |= uint32_t(detail::u(BorderColor32bitBlue, 0, 31));
        dw[3] |= uint32_t(detail::f(BorderColorFloatAlpha, 0));
        dw[3] |= uint32_t(detail::u(BorderColor32bitAlpha, 0, 31));
    }
};

// struct BINDING_TABLE_STATE (gen80.xml)
struct BINDING_TABLE_STATE {
    static constexpr uint32_t kLength = 1;
    uint64_t SurfaceStatePointer = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::a(SurfaceStatePointer, 6, 31));
    }
};

// struct SF_CLIP_VIEWPORT (gen80.xml)
struct SF_CLIP_VIEWPORT {
    static constexpr uint32_t kLength = 16;
    float ViewportMatrixElementm00 = 0.0f;
    float ViewportMatrixElementm11 = 0.0f;
    float ViewportMatrixElementm22 = 0.0f;
    float ViewportMatrixElementm30 = 0.0f;
    float ViewportMatrixElementm31 = 0.0f;
    float ViewportMatrixElementm32 = 0.0f;
    float XMinClipGuardband = 0.0f;
    float XMaxClipGuardband = 0.0f;
    float YMinClipGuardband = 0.0f;
    float YMaxClipGuardband = 0.0f;
    float XMinViewPort = 0.0f;
    float XMaxViewPort = 0.0f;
    float YMinViewPort = 0.0f;
    float YMaxViewPort = 0.0f;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::f(ViewportMatrixElementm00, 0));
        dw[1] |= uint32_t(detail::f(ViewportMatrixElementm11, 0));
        dw[2] |= uint32_t(detail::f(ViewportMatrixElementm22, 0));
        dw[3] |= uint32_t(detail::f(ViewportMatrixElementm30, 0));
        dw[4] |= uint32_t(detail::f(ViewportMatrixElementm31, 0));
        dw[5] |= uint32_t(detail::f(ViewportMatrixElementm32, 0));
        dw[8] |= uint32_t(detail::f(XMinClipGuardband, 0));
        dw[9] |= uint32_t(detail::f(XMaxClipGuardband, 0));
        dw[10] |= uint32_t(detail::f(YMinClipGuardband, 0));
        dw[11] |= uint32_t(detail::f(YMaxClipGuardband, 0));
        dw[12] |= uint32_t(detail::f(XMinViewPort, 0));
        dw[13] |= uint32_t(detail::f(XMaxViewPort, 0));
        dw[14] |= uint32_t(detail::f(YMinViewPort, 0));
        dw[15] |= uint32_t(detail::f(YMaxViewPort, 0));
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

// struct BLEND_STATE_ENTRY (gen80.xml)
struct BLEND_STATE_ENTRY {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t COLORCLAMP_UNORM = 0;
    static constexpr uint32_t COLORCLAMP_SNORM = 1;
    static constexpr uint32_t COLORCLAMP_RTFORMAT = 2;
    bool WriteDisableBlue = false;
    bool WriteDisableGreen = false;
    bool WriteDisableRed = false;
    bool WriteDisableAlpha = false;
    uint32_t AlphaBlendFunction = 0;
    uint32_t DestinationAlphaBlendFactor = 0;
    uint32_t SourceAlphaBlendFactor = 0;
    uint32_t ColorBlendFunction = 0;
    uint32_t DestinationBlendFactor = 0;
    uint32_t SourceBlendFactor = 0;
    bool ColorBufferBlendEnable = false;
    bool PostBlendColorClampEnable = false;
    bool PreBlendColorClampEnable = false;
    uint32_t ColorClampRange = 0;
    bool PreBlendSourceOnlyClampEnable = false;
    uint32_t LogicOpFunction = 0;
    bool LogicOpEnable = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(WriteDisableBlue, 0, 0));
        dw[0] |= uint32_t(detail::u(WriteDisableGreen, 1, 1));
        dw[0] |= uint32_t(detail::u(WriteDisableRed, 2, 2));
        dw[0] |= uint32_t(detail::u(WriteDisableAlpha, 3, 3));
        dw[0] |= uint32_t(detail::u(AlphaBlendFunction, 5, 7));
        dw[0] |= uint32_t(detail::u(DestinationAlphaBlendFactor, 8, 12));
        dw[0] |= uint32_t(detail::u(SourceAlphaBlendFactor, 13, 17));
        dw[0] |= uint32_t(detail::u(ColorBlendFunction, 18, 20));
        dw[0] |= uint32_t(detail::u(DestinationBlendFactor, 21, 25));
        dw[0] |= uint32_t(detail::u(SourceBlendFactor, 26, 30));
        dw[0] |= uint32_t(detail::u(ColorBufferBlendEnable, 31, 31));
        dw[1] |= uint32_t(detail::u(PostBlendColorClampEnable, 0, 0));
        dw[1] |= uint32_t(detail::u(PreBlendColorClampEnable, 1, 1));
        dw[1] |= uint32_t(detail::u(ColorClampRange, 2, 3));
        dw[1] |= uint32_t(detail::u(PreBlendSourceOnlyClampEnable, 4, 4));
        dw[1] |= uint32_t(detail::u(LogicOpFunction, 27, 30));
        dw[1] |= uint32_t(detail::u(LogicOpEnable, 31, 31));
    }
};

// struct BLEND_STATE (gen80.xml)
struct BLEND_STATE {
    static constexpr uint32_t kLength = 1;
    uint32_t YDitherOffset = 0;
    uint32_t XDitherOffset = 0;
    bool ColorDitherEnable = false;
    uint32_t AlphaTestFunction = 0;
    bool AlphaTestEnable = false;
    bool AlphaToCoverageDitherEnable = false;
    bool AlphaToOneEnable = false;
    bool IndependentAlphaBlendEnable = false;
    bool AlphaToCoverageEnable = false;
    // variable length: 64-bit elements from dword 1 bit 0, appended by the caller:
    //   Entry (bits 0..63, BLEND_STATE_ENTRY)
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(YDitherOffset, 19, 20));
        dw[0] |= uint32_t(detail::u(XDitherOffset, 21, 22));
        dw[0] |= uint32_t(detail::u(ColorDitherEnable, 23, 23));
        dw[0] |= uint32_t(detail::u(AlphaTestFunction, 24, 26));
        dw[0] |= uint32_t(detail::u(AlphaTestEnable, 27, 27));
        dw[0] |= uint32_t(detail::u(AlphaToCoverageDitherEnable, 28, 28));
        dw[0] |= uint32_t(detail::u(AlphaToOneEnable, 29, 29));
        dw[0] |= uint32_t(detail::u(IndependentAlphaBlendEnable, 30, 30));
        dw[0] |= uint32_t(detail::u(AlphaToCoverageEnable, 31, 31));
    }
};

// struct COLOR_CALC_STATE (gen90.xml)
struct COLOR_CALC_STATE {
    static constexpr uint32_t kLength = 6;
    static constexpr uint32_t ALPHATEST_UNORM8 = 0;
    static constexpr uint32_t ALPHATEST_FLOAT32 = 1;
    uint32_t AlphaTestFormat = 0;
    bool RoundDisableFunctionDisable = false;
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
        dw[1] |= uint32_t(detail::u(AlphaReferenceValueAsUNORM8, 0, 31));
        dw[1] |= uint32_t(detail::f(AlphaReferenceValueAsFLOAT32, 0));
        dw[2] |= uint32_t(detail::f(BlendConstantColorRed, 0));
        dw[3] |= uint32_t(detail::f(BlendConstantColorGreen, 0));
        dw[4] |= uint32_t(detail::f(BlendConstantColorBlue, 0));
        dw[5] |= uint32_t(detail::f(BlendConstantColorAlpha, 0));
    }
};

// struct INTERFACE_DESCRIPTOR_DATA (gen120.xml)
struct INTERFACE_DESCRIPTOR_DATA {
    static constexpr uint32_t kLength = 8;
    static constexpr uint32_t IEEE754 = 0;
    static constexpr uint32_t Alternate = 1;
    static constexpr uint32_t NormalPriority = 0;
    static constexpr uint32_t HighPriority = 1;
    static constexpr uint32_t Ftz = 0;
    static constexpr uint32_t SetByKernel = 1;
    static constexpr uint32_t Nosamplersused = 0;
    static constexpr uint32_t Between1and4samplersused = 1;
    static constexpr uint32_t Between5and8samplersused = 2;
    static constexpr uint32_t Between9and12samplersused = 3;
    static constexpr uint32_t Between13and16samplersused = 4;
    static constexpr uint32_t Encodes0K = 0;
    static constexpr uint32_t Encodes1K = 1;
    static constexpr uint32_t Encodes2K = 2;
    static constexpr uint32_t Encodes4K = 3;
    static constexpr uint32_t Encodes8K = 4;
    static constexpr uint32_t Encodes16K = 5;
    static constexpr uint32_t Encodes32K = 6;
    static constexpr uint32_t Encodes64K = 7;
    static constexpr uint32_t RTNE = 0;
    static constexpr uint32_t RU = 1;
    static constexpr uint32_t RD = 2;
    static constexpr uint32_t RTZ = 3;
    uint64_t KernelStartPointer = 0;
    bool SoftwareExceptionEnable = false;
    bool MaskStackExceptionEnable = false;
    bool IllegalOpcodeExceptionEnable = false;
    uint32_t FloatingPointMode = 0;
    uint32_t ThreadPriority = 0;
    bool SingleProgramFlow = false;
    uint32_t DenormMode = 0;
    bool ThreadPreemptionDisable = false;
    uint32_t SamplerCount = 0;
    uint64_t SamplerStatePointer = 0;
    uint32_t BindingTableEntryCount = 0;
    uint64_t BindingTablePointer = 0;
    uint32_t ConstantURBEntryReadOffset = 0;
    uint32_t ConstantURBEntryReadLength = 0;
    uint32_t NumberofThreadsinGPGPUThreadGroup = 0;
    bool GlobalBarrierEnable = false;
    uint32_t SharedLocalMemorySize = 0;
    bool BarrierEnable = false;
    uint32_t RoundingMode = 0;
    uint32_t CrossThreadConstantDataReadLength = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        detail::put2(dw + 0, detail::a(KernelStartPointer, 6, 47));
        dw[2] |= uint32_t(detail::u(SoftwareExceptionEnable, 7, 7));
        dw[2] |= uint32_t(detail::u(MaskStackExceptionEnable, 11, 11));
        dw[2] |= uint32_t(detail::u(IllegalOpcodeExceptionEnable, 13, 13));
        dw[2] |= uint32_t(detail::u(FloatingPointMode, 16, 16));
        dw[2] |= uint32_t(detail::u(ThreadPriority, 17, 17));
        dw[2] |= uint32_t(detail::u(SingleProgramFlow, 18, 18));
        dw[2] |= uint32_t(detail::u(DenormMode, 19, 19));
        dw[2] |= uint32_t(detail::u(ThreadPreemptionDisable, 20, 20));
        dw[3] |= uint32_t(detail::u(SamplerCount, 2, 4));
        dw[3] |= uint32_t(detail::a(SamplerStatePointer, 5, 31));
        dw[4] |= uint32_t(detail::u(BindingTableEntryCount, 0, 4));
        dw[4] |= uint32_t(detail::a(BindingTablePointer, 5, 15));
        dw[5] |= uint32_t(detail::u(ConstantURBEntryReadOffset, 0, 15));
        dw[5] |= uint32_t(detail::u(ConstantURBEntryReadLength, 16, 31));
        dw[6] |= uint32_t(detail::u(NumberofThreadsinGPGPUThreadGroup, 0, 9));
        dw[6] |= uint32_t(detail::u(GlobalBarrierEnable, 15, 15));
        dw[6] |= uint32_t(detail::u(SharedLocalMemorySize, 16, 20));
        dw[6] |= uint32_t(detail::u(BarrierEnable, 21, 21));
        dw[6] |= uint32_t(detail::u(RoundingMode, 22, 23));
        dw[7] |= uint32_t(detail::u(CrossThreadConstantDataReadLength, 0, 7));
    }
};

// register L3ALLOC (gen120.xml)
struct L3ALLOC {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kNum = 0xb134;
    uint32_t AllocationError = 0;
    uint32_t URBAllocation = 0;
    bool L3FullWayAllocationEnable = false;
    uint32_t ROAllocation = 0;
    uint32_t DCAllocation = 0;
    uint32_t AllAllocation = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(AllocationError, 0, 0));
        dw[0] |= uint32_t(detail::u(URBAllocation, 1, 7));
        dw[0] |= uint32_t(detail::u(L3FullWayAllocationEnable, 9, 9));
        dw[0] |= uint32_t(detail::u(ROAllocation, 11, 17));
        dw[0] |= uint32_t(detail::u(DCAllocation, 18, 24));
        dw[0] |= uint32_t(detail::u(AllAllocation, 25, 31));
    }
};

// register CACHE_MODE_0 (gen110.xml)
struct CACHE_MODE_0 {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kNum = 0x7000;
    bool DisableBytesharingfor3DTYFLOD1surfacesfor3264128bpp = false;
    bool Disableclockgatinginthepixelbackend = false;
    bool HierarchicalZDisable = false;
    bool RCCEvictionPolicy = false;
    bool STCPMAOptimizationDisable = false;
    bool STCReadHitWonlyOptimizationDisable = false;
    bool DepthRelatedCachePipelinedFlushDisable = false;
    bool SamplerL2TLBPrefetchEnable = false;
    bool RCZPMANotPromotedAllocationstalloptimizationDisableduetochangeindepthparameters = false;
    uint32_t MSAACompressionPlaneNumberThresholdforeLLC = 0;
    bool DisableRepackingforCompression = false;
    bool DisableBytesharingfor3DTYFLOD1surfacesfor3264128bppMask = false;
    bool DisableclockgatinginthepixelbackendMask = false;
    bool HierarchicalZDisableMask = false;
    bool RCCEvictionPolicyMask = false;
    bool STCPMAOptimizationDisableMask = false;
    bool STCReadHitWonlyOptimizationDisableMask = false;
    bool DepthRelatedCachePipelinedFlushDisableMask = false;
    bool SamplerL2TLBPrefetchEnableMask = false;
    bool RCZPMANotPromotedAllocationstalloptimizationDisableduetochangeindepthparametersMask = false;
    uint32_t MSAACompressionPlaneNumberThresholdforeLLCMask = 0;
    bool DisableRepackingforCompressionMask = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(DisableBytesharingfor3DTYFLOD1surfacesfor3264128bpp, 0, 0));
        dw[0] |= uint32_t(detail::u(Disableclockgatinginthepixelbackend, 1, 1));
        dw[0] |= uint32_t(detail::u(HierarchicalZDisable, 3, 3));
        dw[0] |= uint32_t(detail::u(RCCEvictionPolicy, 4, 4));
        dw[0] |= uint32_t(detail::u(STCPMAOptimizationDisable, 5, 5));
        dw[0] |= uint32_t(detail::u(STCReadHitWonlyOptimizationDisable, 6, 6));
        dw[0] |= uint32_t(detail::u(DepthRelatedCachePipelinedFlushDisable, 8, 8));
        dw[0] |= uint32_t(detail::u(SamplerL2TLBPrefetchEnable, 9, 9));
        dw[0] |= uint32_t(detail::u(RCZPMANotPromotedAllocationstalloptimizationDisableduetochangeindepthparameters, 10, 10));
        dw[0] |= uint32_t(detail::u(MSAACompressionPlaneNumberThresholdforeLLC, 12, 14));
        dw[0] |= uint32_t(detail::u(DisableRepackingforCompression, 15, 15));
        dw[0] |= uint32_t(detail::u(DisableBytesharingfor3DTYFLOD1surfacesfor3264128bppMask, 16, 16));
        dw[0] |= uint32_t(detail::u(DisableclockgatinginthepixelbackendMask, 17, 17));
        dw[0] |= uint32_t(detail::u(HierarchicalZDisableMask, 19, 19));
        dw[0] |= uint32_t(detail::u(RCCEvictionPolicyMask, 20, 20));
        dw[0] |= uint32_t(detail::u(STCPMAOptimizationDisableMask, 21, 21));
        dw[0] |= uint32_t(detail::u(STCReadHitWonlyOptimizationDisableMask, 22, 22));
        dw[0] |= uint32_t(detail::u(DepthRelatedCachePipelinedFlushDisableMask, 24, 24));
        dw[0] |= uint32_t(detail::u(SamplerL2TLBPrefetchEnableMask, 25, 25));
        dw[0] |= uint32_t(detail::u(RCZPMANotPromotedAllocationstalloptimizationDisableduetochangeindepthparametersMask, 26, 26));
        dw[0] |= uint32_t(detail::u(MSAACompressionPlaneNumberThresholdforeLLCMask, 28, 30));
        dw[0] |= uint32_t(detail::u(DisableRepackingforCompressionMask, 31, 31));
    }
};

// register CACHE_MODE_1 (gen110.xml)
struct CACHE_MODE_1 {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kNum = 0x7004;
    bool PartialResolveDisableInVC = false;
    bool RCZPMAPromoted2NotPromotedAllocationstalloptimizationDisable = false;
    bool MCSCacheDisable = false;
    bool MSCRAWHazardAvoidanceBit = false;
    uint32_t NPEarlyZFailsDisable = 0;
    bool BlendOptimizationFixDisable = false;
    bool ColorCompressionDisable = false;
    bool PartialResolveDisableInVCMask = false;
    bool RCZPMAPromoted2NotPromotedAllocationstalloptimizationDisableMask = false;
    bool MCSCacheDisableMask = false;
    bool MSCRAWHazardAvoidanceBitMask = false;
    bool NPEarlyZFailsDisableMask = false;
    bool BlendOptimizationFixDisableMask = false;
    bool ColorCompressionDisableMask = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(PartialResolveDisableInVC, 1, 1));
        dw[0] |= uint32_t(detail::u(RCZPMAPromoted2NotPromotedAllocationstalloptimizationDisable, 3, 3));
        dw[0] |= uint32_t(detail::u(MCSCacheDisable, 5, 5));
        dw[0] |= uint32_t(detail::u(MSCRAWHazardAvoidanceBit, 9, 9));
        dw[0] |= uint32_t(detail::u(NPEarlyZFailsDisable, 13, 13));
        dw[0] |= uint32_t(detail::u(BlendOptimizationFixDisable, 14, 14));
        dw[0] |= uint32_t(detail::u(ColorCompressionDisable, 15, 15));
        dw[0] |= uint32_t(detail::u(PartialResolveDisableInVCMask, 17, 17));
        dw[0] |= uint32_t(detail::u(RCZPMAPromoted2NotPromotedAllocationstalloptimizationDisableMask, 19, 19));
        dw[0] |= uint32_t(detail::u(MCSCacheDisableMask, 21, 21));
        dw[0] |= uint32_t(detail::u(MSCRAWHazardAvoidanceBitMask, 25, 25));
        dw[0] |= uint32_t(detail::u(NPEarlyZFailsDisableMask, 29, 29));
        dw[0] |= uint32_t(detail::u(BlendOptimizationFixDisableMask, 30, 30));
        dw[0] |= uint32_t(detail::u(ColorCompressionDisableMask, 31, 31));
    }
};

// register CS_CHICKEN1 (gen110.xml)
struct CS_CHICKEN1 {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kNum = 0x2580;
    static constexpr uint32_t MidcmdbufferPreemption = 0;
    static constexpr uint32_t ObjectLevelPreemption = 1;
    static constexpr uint32_t MidthreadPreemption = 0;
    static constexpr uint32_t ThreadGroupPreemption = 1;
    static constexpr uint32_t CommandLevelPreemption = 2;
    uint32_t ReplayMode = 0;
    uint32_t MediaAndGPGPUPreemptionControl = 0;
    bool DisablePreemptionandHighPriorityPausingdueto3DPRIMITIVECommand = false;
    bool ReplayModeMask = false;
    uint32_t MediaAndGPGPUPreemptionControlMask = 0;
    bool DisablePreemptionandHighPriorityPausingdueto3DPRIMITIVECommandMask = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(ReplayMode, 0, 0));
        dw[0] |= uint32_t(detail::u(MediaAndGPGPUPreemptionControl, 1, 2));
        dw[0] |= uint32_t(detail::u(DisablePreemptionandHighPriorityPausingdueto3DPRIMITIVECommand, 10, 10));
        dw[0] |= uint32_t(detail::u(ReplayModeMask, 16, 16));
        dw[0] |= uint32_t(detail::u(MediaAndGPGPUPreemptionControlMask, 17, 18));
        dw[0] |= uint32_t(detail::u(DisablePreemptionandHighPriorityPausingdueto3DPRIMITIVECommandMask, 26, 26));
    }
};

// register CS_DEBUG_MODE2 (gen90.xml)
struct CS_DEBUG_MODE2 {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kNum = 0x20d8;
    bool _3DRenderingInstructionDisable = false;
    bool MediaInstructionDisable = false;
    bool CONSTANT_BUFFERAddressOffsetDisable = false;
    bool DisableGatheratSetShader = false;
    bool _3DRenderingInstructionDisableMask = false;
    bool MediaInstructionDisableMask = false;
    bool CONSTANT_BUFFERAddressOffsetDisableMask = false;
    bool DisableGatheratSetShaderMask = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(_3DRenderingInstructionDisable, 0, 0));
        dw[0] |= uint32_t(detail::u(MediaInstructionDisable, 1, 1));
        dw[0] |= uint32_t(detail::u(CONSTANT_BUFFERAddressOffsetDisable, 4, 4));
        dw[0] |= uint32_t(detail::u(DisableGatheratSetShader, 7, 7));
        dw[0] |= uint32_t(detail::u(_3DRenderingInstructionDisableMask, 16, 16));
        dw[0] |= uint32_t(detail::u(MediaInstructionDisableMask, 17, 17));
        dw[0] |= uint32_t(detail::u(CONSTANT_BUFFERAddressOffsetDisableMask, 20, 20));
        dw[0] |= uint32_t(detail::u(DisableGatheratSetShaderMask, 23, 23));
    }
};

// register COMMON_SLICE_CHICKEN1 (gen120.xml)
struct COMMON_SLICE_CHICKEN1 {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kNum = 0x7010;
    bool HIZPlaneOptimizationdisablebit = false;
    bool RCCRHWOOptimizationDisable = false;
    bool HIZPlaneOptimizationdisablebitMask = false;
    bool RCCRHWOOptimizationDisableMask = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(HIZPlaneOptimizationdisablebit, 9, 9));
        dw[0] |= uint32_t(detail::u(RCCRHWOOptimizationDisable, 14, 14));
        dw[0] |= uint32_t(detail::u(HIZPlaneOptimizationdisablebitMask, 25, 25));
        dw[0] |= uint32_t(detail::u(RCCRHWOOptimizationDisableMask, 30, 30));
    }
};

// register COMMON_SLICE_CHICKEN3 (gen110.xml)
struct COMMON_SLICE_CHICKEN3 {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kNum = 0x7304;
    uint32_t PSThreadPanicDispatch = 0;
    bool StateCachePerfFixDisabled = false;
    uint32_t PSThreadPanicDispatchMask = 0;
    bool StateCachePerfFixDisabledMask = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(PSThreadPanicDispatch, 6, 7));
        dw[0] |= uint32_t(detail::u(StateCachePerfFixDisabled, 13, 13));
        dw[0] |= uint32_t(detail::u(PSThreadPanicDispatchMask, 22, 23));
        dw[0] |= uint32_t(detail::u(StateCachePerfFixDisabledMask, 29, 29));
    }
};

// register COMMON_SLICE_CHICKEN4 (gen110.xml)
struct COMMON_SLICE_CHICKEN4 {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kNum = 0x7300;
    bool EnableHardwareFilteringinWM = false;
    bool EnableHardwareFilteringinWMMask = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(EnableHardwareFilteringinWM, 5, 5));
        dw[0] |= uint32_t(detail::u(EnableHardwareFilteringinWMMask, 21, 21));
    }
};

// register HIZ_CHICKEN (gen120.xml)
struct HIZ_CHICKEN {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kNum = 0x7018;
    bool HZDepthTestLEGEOptimizationDisable = false;
    bool HZDepthTestLEGEOptimizationDisableMask = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(HZDepthTestLEGEOptimizationDisable, 13, 13));
        dw[0] |= uint32_t(detail::u(HZDepthTestLEGEOptimizationDisableMask, 29, 29));
    }
};

// register GT_MODE (gen110.xml)
struct GT_MODE {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kNum = 0x7008;
    static constexpr uint32_t BTP_15_5 = 0;
    static constexpr uint32_t BTP_18_8 = 1;
    uint32_t BindingTableAlignment = 0;
    bool BindingTableAlignmentMask = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(BindingTableAlignment, 10, 10));
        dw[0] |= uint32_t(detail::u(BindingTableAlignmentMask, 26, 26));
    }
};

// register HALF_SLICE_CHICKEN7 (gen110.xml)
struct HALF_SLICE_CHICKEN7 {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kNum = 0xe194;
    bool EnabledTexelOffsetPrecisionFix = false;
    bool EnabledTexelOffsetPrecisionFixMask = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(EnabledTexelOffsetPrecisionFix, 1, 1));
        dw[0] |= uint32_t(detail::u(EnabledTexelOffsetPrecisionFixMask, 17, 17));
    }
};

// register SLICE_COMMON_ECO_CHICKEN1 (gen110.xml)
struct SLICE_COMMON_ECO_CHICKEN1 {
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t kNum = 0x731c;
    bool StateCacheRedirectToCSSectionEnable = false;
    bool StateCacheRedirectToCSSectionEnableMask = false;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        dw[0] |= uint32_t(detail::u(StateCacheRedirectToCSSectionEnable, 11, 11));
        dw[0] |= uint32_t(detail::u(StateCacheRedirectToCSSectionEnableMask, 27, 27));
    }
};

// register CL_INVOCATION_COUNT (gen70.xml)
struct CL_INVOCATION_COUNT {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kNum = 0x2338;
    uint64_t CLInvocationCountReport = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        detail::put2(dw + 0, detail::u(CLInvocationCountReport, 0, 63));
    }
};

// register CL_PRIMITIVES_COUNT (gen70.xml)
struct CL_PRIMITIVES_COUNT {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kNum = 0x2340;
    uint64_t CLPrimitivesCountReport = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        detail::put2(dw + 0, detail::u(CLPrimitivesCountReport, 0, 63));
    }
};

// register PS_INVOCATION_COUNT (gen70.xml)
struct PS_INVOCATION_COUNT {
    static constexpr uint32_t kLength = 2;
    static constexpr uint32_t kNum = 0x2348;
    uint64_t PSInvocationCountReport = 0;
    void pack(uint32_t* dw) const {
        for (uint32_t i = 0; i < kLength; ++i) dw[i] = 0;
        detail::put2(dw + 0, detail::u(PSInvocationCountReport, 0, 63));
    }
};

} // namespace fb::xe::gx
