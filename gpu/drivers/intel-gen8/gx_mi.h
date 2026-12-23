// Intel Gen8 to Gen11 command packers: MI commands, PIPE_CONTROL, STATE_BASE_ADDRESS, 3D pointers, allocation and small 3D state
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "gx.h"

namespace fb::gen8::gx {

namespace pk {

// Graphics addresses of BDW and SKL end at bit 47, ICL fields go to bit 63
template <uint32_t G> constexpr uint32_t kAddrTop = G >= 110 ? 63 : 47;

// One dword of 32-bit state offset at lo..31, the low bits stay zero
constexpr uint32_t off(uint64_t v, uint32_t lo, uint32_t hi = 31) { return static_cast<uint32_t>(a(v, lo, hi)); }

// The 3DSTATE_*_VS/HS/DS/GS/PS families differ only in the sub-opcode
inline void ptr_cmd(uint32_t* dw, uint32_t op, uint32_t subop, uint32_t len, uint32_t v) {
    dw[0] = gfxpipe(3, op, subop, len), dw[1] = v;
}
inline void urb_cmd(uint32_t* dw, uint32_t subop, uint32_t len, uint32_t start, uint32_t size, uint32_t entries) {
    ptr_cmd(dw, 0, subop, len, static_cast<uint32_t>(u(start, 25, 31) | u(size, 16, 24) | u(entries, 0, 15)));
}

} // namespace pk

// SKL vol 2a, BDW vol 2b, ICL vol 2a
template <uint32_t G> struct PIPE_CONTROL {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 6, kBias = 2;
    static constexpr uint32_t DAT_PPGTT = 0, DAT_GGTT = 1;
    static constexpr uint32_t NoWrite = 0, WriteImmediateData = 1, WritePSDepthCount = 2, WriteTimestamp = 3;
    uint32_t DWordLength = kLength - kBias;
    bool CommandCacheInvalidateEnable = false; // ICL
    bool TileCacheFlushEnable = false;         // ICL
    bool FlushLLC = false;                     // SKL+
    uint32_t DestinationAddressType = DAT_PPGTT;
    bool LRIPostSyncOperation = false;
    bool StoreDataIndex = false;
    bool CommandStreamerStallEnable = false;
    bool GlobalSnapshotCountReset = false;
    bool TLBInvalidate = false;
    bool PSDSyncEnable = false; // ICL
    bool GenericMediaStateClear = false;
    uint32_t PostSyncOperation = NoWrite;
    bool DepthStallEnable = false;
    bool RenderTargetCacheFlushEnable = false;
    bool InstructionCacheInvalidateEnable = false;
    bool TextureCacheInvalidationEnable = false;
    bool IndirectStatePointersDisable = false;
    bool NotifyEnable = false;
    bool PipeControlFlushEnable = false;
    bool DCFlushEnable = false;
    bool VFCacheInvalidationEnable = false;
    bool ConstantCacheInvalidationEnable = false;
    bool StateCacheInvalidationEnable = false;
    bool StallAtPixelScoreboard = false;
    bool DepthCacheFlushEnable = false;
    uint64_t Address = 0;
    uint64_t ImmediateData = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 2, 0, DWordLength);
        uint64_t v = u(DestinationAddressType, 24, 24) | u(LRIPostSyncOperation, 23, 23) | u(StoreDataIndex, 21, 21) |
                     u(CommandStreamerStallEnable, 20, 20) | u(GlobalSnapshotCountReset, 19, 19) | u(TLBInvalidate, 18, 18) |
                     u(GenericMediaStateClear, 16, 16) | u(PostSyncOperation, 14, 15) | u(DepthStallEnable, 13, 13) |
                     u(RenderTargetCacheFlushEnable, 12, 12) | u(InstructionCacheInvalidateEnable, 11, 11) |
                     u(TextureCacheInvalidationEnable, 10, 10) | u(IndirectStatePointersDisable, 9, 9) | u(NotifyEnable, 8, 8) |
                     u(PipeControlFlushEnable, 7, 7) | u(DCFlushEnable, 5, 5) | u(VFCacheInvalidationEnable, 4, 4) |
                     u(ConstantCacheInvalidationEnable, 3, 3) | u(StateCacheInvalidationEnable, 2, 2) |
                     u(StallAtPixelScoreboard, 1, 1) | u(DepthCacheFlushEnable, 0, 0);
        if constexpr (G >= 90) v |= u(FlushLLC, 26, 26);
        if constexpr (G >= 110) v |= u(CommandCacheInvalidateEnable, 29, 29) | u(TileCacheFlushEnable, 28, 28) | u(PSDSyncEnable, 17, 17);
        dw[1] = static_cast<uint32_t>(v);
        put64(dw + 2, a(Address, 2, kAddrTop<G>));
        put64(dw + 4, ImmediateData);
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a; SKL adds the bindless surface state, ICL the bindless sampler state
template <uint32_t G> struct STATE_BASE_ADDRESS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = G >= 110 ? 22 : G >= 90 ? 19 : 16, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t GeneralStateBaseAddress = 0;
    uint32_t GeneralStateMOCS = 0;
    bool GeneralStateBaseAddressModifyEnable = false;
    uint32_t StatelessDataPortAccessMOCS = 0;
    uint64_t SurfaceStateBaseAddress = 0;
    uint32_t SurfaceStateMOCS = 0;
    bool SurfaceStateBaseAddressModifyEnable = false;
    uint64_t DynamicStateBaseAddress = 0;
    uint32_t DynamicStateMOCS = 0;
    bool DynamicStateBaseAddressModifyEnable = false;
    uint64_t IndirectObjectBaseAddress = 0;
    uint32_t IndirectObjectMOCS = 0;
    bool IndirectObjectBaseAddressModifyEnable = false;
    uint64_t InstructionBaseAddress = 0;
    uint32_t InstructionMOCS = 0;
    bool InstructionBaseAddressModifyEnable = false;
    uint32_t GeneralStateBufferSize = 0; // in 4 KB pages
    bool GeneralStateBufferSizeModifyEnable = false;
    uint32_t DynamicStateBufferSize = 0;
    bool DynamicStateBufferSizeModifyEnable = false;
    uint32_t IndirectObjectBufferSize = 0;
    bool IndirectObjectBufferSizeModifyEnable = false;
    uint32_t InstructionBufferSize = 0;
    bool InstructionBuffersizeModifyEnable = false;
    uint64_t BindlessSurfaceStateBaseAddress = 0; // SKL+
    uint32_t BindlessSurfaceStateMOCS = 0;
    bool BindlessSurfaceStateBaseAddressModifyEnable = false;
    uint32_t BindlessSurfaceStateSize = 0;
    uint64_t BindlessSamplerStateBaseAddress = 0; // ICL
    uint32_t BindlessSamplerStateMOCS = 0;
    bool BindlessSamplerStateBaseAddressModifyEnable = false;
    uint32_t BindlessSamplerStateBufferSize = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        const auto base = [dw](uint32_t at, uint64_t addr, uint32_t mocs, bool modify) {
            put64(dw + at, a(addr, 12, 63) | u(mocs, 4, 10) | u(modify, 0, 0));
        };
        const auto size = [](uint32_t pages, bool modify) { return static_cast<uint32_t>(u(pages, 12, 31) | u(modify, 0, 0)); };
        dw[0] = gfxpipe(0, 1, 1, DWordLength);
        base(1, GeneralStateBaseAddress, GeneralStateMOCS, GeneralStateBaseAddressModifyEnable);
        dw[3] = static_cast<uint32_t>(u(StatelessDataPortAccessMOCS, 16, 22));
        base(4, SurfaceStateBaseAddress, SurfaceStateMOCS, SurfaceStateBaseAddressModifyEnable);
        base(6, DynamicStateBaseAddress, DynamicStateMOCS, DynamicStateBaseAddressModifyEnable);
        base(8, IndirectObjectBaseAddress, IndirectObjectMOCS, IndirectObjectBaseAddressModifyEnable);
        base(10, InstructionBaseAddress, InstructionMOCS, InstructionBaseAddressModifyEnable);
        dw[12] = size(GeneralStateBufferSize, GeneralStateBufferSizeModifyEnable);
        dw[13] = size(DynamicStateBufferSize, DynamicStateBufferSizeModifyEnable);
        dw[14] = size(IndirectObjectBufferSize, IndirectObjectBufferSizeModifyEnable);
        dw[15] = size(InstructionBufferSize, InstructionBuffersizeModifyEnable);
        if constexpr (G >= 90) {
            base(16, BindlessSurfaceStateBaseAddress, BindlessSurfaceStateMOCS, BindlessSurfaceStateBaseAddressModifyEnable);
            dw[18] = size(BindlessSurfaceStateSize, false);
        }
        if constexpr (G >= 110) {
            base(19, BindlessSamplerStateBaseAddress, BindlessSamplerStateMOCS, BindlessSamplerStateBaseAddressModifyEnable);
            dw[21] = size(BindlessSamplerStateBufferSize, false);
        }
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a; BDW has only the selection, SKL adds mask and clock gating, ICL power gating
template <uint32_t G> struct PIPELINE_SELECT {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 1, kBias = 1;
    static constexpr uint32_t _3D = 0, Media = 1, GPGPU = 2;
    uint32_t MaskBits = 0;
    bool MediaSamplerPowerClockGateDisable = false;
    bool ForceMediaAwake = false;
    bool MediaSamplerDOPClockGateEnable = false;
    bool RenderSamplerPowerGateEnable = false;
    bool RenderSliceCommonPowerGateEnable = false;
    uint32_t PipelineSelection = _3D;

    void pack(uint32_t* dw) const {
        using namespace pk;
        uint64_t v = gfxpipe(1, 1, 4, 0) | u(PipelineSelection, 0, 1);
        if constexpr (G >= 90) v |= u(MaskBits, 8, 15) | u(ForceMediaAwake, 5, 5) | u(MediaSamplerDOPClockGateEnable, 4, 4);
        if constexpr (G >= 110)
            v |= u(MediaSamplerPowerClockGateDisable, 6, 6) | u(RenderSamplerPowerGateEnable, 3, 3) | u(RenderSliceCommonPowerGateEnable, 2, 2);
        dw[0] = static_cast<uint32_t>(v);
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a; ICL adds the CS MMIO start offset bit. More pairs follow when callers raise DWordLength.
template <uint32_t G> struct MI_LOAD_REGISTER_IMM {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 3, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    bool AddCSMMIOStartOffset = false;
    uint32_t ByteWriteDisables = 0;
    uint64_t RegisterOffset = 0;
    uint32_t DataDWord = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        uint64_t v = mi(0x22, DWordLength) | u(ByteWriteDisables, 8, 11);
        if constexpr (G >= 110) v |= u(AddCSMMIOStartOffset, 19, 19);
        dw[0] = static_cast<uint32_t>(v);
        dw[1] = off(RegisterOffset, 2, 22), dw[2] = DataDWord;
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a; ICL adds the CS MMIO start offset bit
template <uint32_t G> struct MI_LOAD_REGISTER_MEM {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 4, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    bool UseGlobalGTT = false;
    bool AsyncModeEnable = false;
    bool AddCSMMIOStartOffset = false;
    uint64_t RegisterAddress = 0;
    uint64_t MemoryAddress = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        uint64_t v = mi(0x29, DWordLength) | u(UseGlobalGTT, 22, 22) | u(AsyncModeEnable, 21, 21);
        if constexpr (G >= 110) v |= u(AddCSMMIOStartOffset, 19, 19);
        dw[0] = static_cast<uint32_t>(v);
        dw[1] = off(RegisterAddress, 2, 22);
        put64(dw + 2, a(MemoryAddress, 2, 63));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a; ICL adds the CS MMIO start offset bits
template <uint32_t G> struct MI_LOAD_REGISTER_REG {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 3, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    bool AddCSMMIOStartOffsetDestination = false;
    bool AddCSMMIOStartOffsetSource = false;
    uint64_t SourceRegisterAddress = 0;
    uint64_t DestinationRegisterAddress = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        uint64_t v = mi(0x2a, DWordLength);
        if constexpr (G >= 110) v |= u(AddCSMMIOStartOffsetDestination, 19, 19) | u(AddCSMMIOStartOffsetSource, 18, 18);
        dw[0] = static_cast<uint32_t>(v);
        dw[1] = off(SourceRegisterAddress, 2, 22), dw[2] = off(DestinationRegisterAddress, 2, 22);
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a; ICL adds the CS MMIO start offset bit
template <uint32_t G> struct MI_STORE_REGISTER_MEM {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 4, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    bool UseGlobalGTT = false;
    bool PredicateEnable = false;
    bool AddCSMMIOStartOffset = false;
    uint64_t RegisterAddress = 0;
    uint64_t MemoryAddress = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        uint64_t v = mi(0x24, DWordLength) | u(UseGlobalGTT, 22, 22) | u(PredicateEnable, 21, 21);
        if constexpr (G >= 110) v |= u(AddCSMMIOStartOffset, 19, 19);
        dw[0] = static_cast<uint32_t>(v);
        dw[1] = off(RegisterAddress, 2, 22);
        put64(dw + 2, a(MemoryAddress, 2, 63));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a; the address ends at bit 47 before ICL. Callers append Data DWord 1 and more.
template <uint32_t G> struct MI_STORE_DATA_IMM {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 4, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    bool UseGlobalGTT = false;
    bool StoreQword = false;
    uint64_t Address = 0;
    bool CoreModeEnable = false;
    uint32_t DataDWord0 = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = static_cast<uint32_t>(mi(0x20, 0) | u(UseGlobalGTT, 22, 22) | u(StoreQword, 21, 21) | u(DWordLength, 0, 9));
        put64(dw + 1, a(Address, 2, kAddrTop<G>) | u(CoreModeEnable, 0, 0));
        dw[3] = DataDWord0;
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a (MI_MEM_TO_MEM); the addresses end at bit 47 before ICL
template <uint32_t G> struct MI_COPY_MEM_MEM {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 5, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    bool UseGlobalGTTSource = false;
    bool UseGlobalGTTDestination = false;
    uint64_t DestinationMemoryAddress = 0;
    uint64_t SourceMemoryAddress = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = static_cast<uint32_t>(mi(0x2e, DWordLength) | u(UseGlobalGTTSource, 22, 22) | u(UseGlobalGTTDestination, 21, 21));
        put64(dw + 1, a(DestinationMemoryAddress, 2, kAddrTop<G>));
        put64(dw + 3, a(SourceMemoryAddress, 2, kAddrTop<G>));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a; callers append DWordLength + 1 ALU instructions
template <uint32_t G> struct MI_MATH {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 1, kBias = 2;
    uint32_t DWordLength = 0;

    void pack(uint32_t* dw) const { dw[0] = pk::mi(0x1a, DWordLength); }
};

// SKL vol 7, BDW vol 7, ICL vol 8 (CS ALU programming): one dword of the MI_MATH payload
template <uint32_t G> struct MI_MATH_ALU_INSTRUCTION {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 1;
    static constexpr uint32_t MI_ALU_NOOP = 0x000, MI_ALU_LOAD = 0x080, MI_ALU_LOADINV = 0x480, MI_ALU_LOAD0 = 0x081;
    static constexpr uint32_t MI_ALU_LOAD1 = 0x481, MI_ALU_ADD = 0x100, MI_ALU_SUB = 0x101, MI_ALU_AND = 0x102;
    static constexpr uint32_t MI_ALU_OR = 0x103, MI_ALU_XOR = 0x104, MI_ALU_STORE = 0x180, MI_ALU_STOREINV = 0x580;
    static constexpr uint32_t MI_ALU_REG0 = 0x0, MI_ALU_REG1 = 0x1, MI_ALU_REG2 = 0x2, MI_ALU_REG3 = 0x3, MI_ALU_REG4 = 0x4;
    static constexpr uint32_t MI_ALU_REG5 = 0x5, MI_ALU_REG6 = 0x6, MI_ALU_REG7 = 0x7, MI_ALU_REG8 = 0x8, MI_ALU_REG9 = 0x9;
    static constexpr uint32_t MI_ALU_REG10 = 0xa, MI_ALU_REG11 = 0xb, MI_ALU_REG12 = 0xc, MI_ALU_REG13 = 0xd;
    static constexpr uint32_t MI_ALU_REG14 = 0xe, MI_ALU_REG15 = 0xf;
    static constexpr uint32_t MI_ALU_SRCA = 0x20, MI_ALU_SRCB = 0x21, MI_ALU_ACCU = 0x31, MI_ALU_ZF = 0x32, MI_ALU_CF = 0x33;
    uint32_t ALUOpcode = MI_ALU_NOOP;
    uint32_t Operand1 = 0;
    uint32_t Operand2 = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = static_cast<uint32_t>(u(ALUOpcode, 20, 31) | u(Operand1, 10, 19) | u(Operand2, 0, 9));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a
template <uint32_t G> struct MI_PREDICATE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 1, kBias = 1;
    static constexpr uint32_t LOAD_KEEP = 0, LOAD_LOAD = 2, LOAD_LOADINV = 3;
    static constexpr uint32_t COMBINE_SET = 0, COMBINE_AND = 1, COMBINE_OR = 2, COMBINE_XOR = 3;
    static constexpr uint32_t COMPARE_TRUE = 0, COMPARE_FALSE = 1, COMPARE_SRCS_EQUAL = 2, COMPARE_DELTAS_EQUAL = 3;
    uint32_t LoadOperation = LOAD_KEEP;
    uint32_t CombineOperation = COMBINE_SET;
    uint32_t CompareOperation = COMPARE_TRUE;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = static_cast<uint32_t>(mi(0x0c, 0) | u(LoadOperation, 6, 7) | u(CombineOperation, 3, 4) | u(CompareOperation, 0, 1));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a; ICL adds POSH and the extended parameters, which callers append
template <uint32_t G> struct T3DPRIMITIVE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 7, kBias = 2;
    static constexpr uint32_t SEQUENTIAL = 0, RANDOM = 1;
    uint32_t DWordLength = kLength - kBias;
    bool POSHEnable = false;
    bool ExtendedParametersPresent = false;
    bool IndirectParameterEnable = false;
    bool UAVCoherencyRequired = false;
    bool PredicateEnable = false;
    bool EndOffsetEnable = false;
    uint32_t VertexAccessType = SEQUENTIAL;
    uint32_t PrimitiveTopologyType = 0;
    uint32_t VertexCountPerInstance = 0;
    uint32_t StartVertexLocation = 0;
    uint32_t InstanceCount = 0;
    uint32_t StartInstanceLocation = 0;
    int32_t BaseVertexLocation = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        uint64_t v = gfxpipe(3, 3, 0, DWordLength) | u(IndirectParameterEnable, 10, 10) | u(UAVCoherencyRequired, 9, 9) |
                     u(PredicateEnable, 8, 8);
        if constexpr (G >= 110) v |= u(POSHEnable, 12, 12) | u(ExtendedParametersPresent, 11, 11);
        dw[0] = static_cast<uint32_t>(v);
        dw[1] = static_cast<uint32_t>(u(EndOffsetEnable, 9, 9) | u(VertexAccessType, 8, 8) | u(PrimitiveTopologyType, 0, 5));
        dw[2] = VertexCountPerInstance, dw[3] = StartVertexLocation, dw[4] = InstanceCount, dw[5] = StartInstanceLocation;
        dw[6] = static_cast<uint32_t>(BaseVertexLocation);
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_BINDING_TABLE_POINTERS_BODY: offsets from Surface State Base Address
template <uint32_t G> struct T3DSTATE_BINDING_TABLE_POINTERS_VS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t PointertoVSBindingTable = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x26, DWordLength, pk::off(PointertoVSBindingTable, 5, 15)); }
};

template <uint32_t G> struct T3DSTATE_BINDING_TABLE_POINTERS_HS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t PointertoHSBindingTable = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x27, DWordLength, pk::off(PointertoHSBindingTable, 5, 15)); }
};

template <uint32_t G> struct T3DSTATE_BINDING_TABLE_POINTERS_DS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t PointertoDSBindingTable = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x28, DWordLength, pk::off(PointertoDSBindingTable, 5, 15)); }
};

template <uint32_t G> struct T3DSTATE_BINDING_TABLE_POINTERS_GS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t PointertoGSBindingTable = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x29, DWordLength, pk::off(PointertoGSBindingTable, 5, 15)); }
};

template <uint32_t G> struct T3DSTATE_BINDING_TABLE_POINTERS_PS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t PointertoPSBindingTable = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x2a, DWordLength, pk::off(PointertoPSBindingTable, 5, 15)); }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_SAMPLER_STATE_POINTERS_BODY: offsets from Dynamic State Base Address
template <uint32_t G> struct T3DSTATE_SAMPLER_STATE_POINTERS_VS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t PointertoVSSamplerState = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x2b, DWordLength, pk::off(PointertoVSSamplerState, 5)); }
};

template <uint32_t G> struct T3DSTATE_SAMPLER_STATE_POINTERS_HS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t PointertoHSSamplerState = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x2c, DWordLength, pk::off(PointertoHSSamplerState, 5)); }
};

template <uint32_t G> struct T3DSTATE_SAMPLER_STATE_POINTERS_DS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t PointertoDSSamplerState = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x2d, DWordLength, pk::off(PointertoDSSamplerState, 5)); }
};

template <uint32_t G> struct T3DSTATE_SAMPLER_STATE_POINTERS_GS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t PointertoGSSamplerState = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x2e, DWordLength, pk::off(PointertoGSSamplerState, 5)); }
};

template <uint32_t G> struct T3DSTATE_SAMPLER_STATE_POINTERS_PS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t PointertoPSSamplerState = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x2f, DWordLength, pk::off(PointertoPSSamplerState, 5)); }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_VIEWPORT_STATE_POINTERS_CC_BODY
template <uint32_t G> struct T3DSTATE_VIEWPORT_STATE_POINTERS_CC {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t CCViewportPointer = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x23, DWordLength, pk::off(CCViewportPointer, 5)); }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP_BODY
template <uint32_t G> struct T3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t SFClipViewportPointer = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x21, DWordLength, pk::off(SFClipViewportPointer, 6)); }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_SCISSOR_STATE_POINTERS_BODY
template <uint32_t G> struct T3DSTATE_SCISSOR_STATE_POINTERS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t ScissorRectPointer = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x0f, DWordLength, pk::off(ScissorRectPointer, 5)); }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_BLEND_STATE_POINTERS_BODY
template <uint32_t G> struct T3DSTATE_BLEND_STATE_POINTERS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t BlendStatePointer = 0;
    bool BlendStatePointerValid = false;
    void pack(uint32_t* dw) const {
        pk::ptr_cmd(dw, 0, 0x24, DWordLength, pk::off(BlendStatePointer, 6) | static_cast<uint32_t>(BlendStatePointerValid));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_CC_STATE_POINTERS_BODY
template <uint32_t G> struct T3DSTATE_CC_STATE_POINTERS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint64_t ColorCalcStatePointer = 0;
    bool ColorCalcStatePointerValid = false;
    void pack(uint32_t* dw) const {
        pk::ptr_cmd(dw, 0, 0x0e, DWordLength, pk::off(ColorCalcStatePointer, 6) | static_cast<uint32_t>(ColorCalcStatePointerValid));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a: offset and size in KB. The sub-opcode stays settable for loops over the stages.
template <uint32_t G> struct T3DSTATE_PUSH_CONSTANT_ALLOC_VS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t _3DCommandSubOpcode = 0x12;
    uint32_t ConstantBufferOffset = 0;
    uint32_t ConstantBufferSize = 0;
    void pack(uint32_t* dw) const {
        pk::ptr_cmd(dw, 1, _3DCommandSubOpcode, DWordLength,
                    static_cast<uint32_t>(pk::u(ConstantBufferOffset, 16, 20) | pk::u(ConstantBufferSize, 0, 5)));
    }
};

template <uint32_t G> struct T3DSTATE_PUSH_CONSTANT_ALLOC_HS : T3DSTATE_PUSH_CONSTANT_ALLOC_VS<G> {
    T3DSTATE_PUSH_CONSTANT_ALLOC_HS() { this->_3DCommandSubOpcode = 0x13; }
};

template <uint32_t G> struct T3DSTATE_PUSH_CONSTANT_ALLOC_DS : T3DSTATE_PUSH_CONSTANT_ALLOC_VS<G> {
    T3DSTATE_PUSH_CONSTANT_ALLOC_DS() { this->_3DCommandSubOpcode = 0x14; }
};

template <uint32_t G> struct T3DSTATE_PUSH_CONSTANT_ALLOC_GS : T3DSTATE_PUSH_CONSTANT_ALLOC_VS<G> {
    T3DSTATE_PUSH_CONSTANT_ALLOC_GS() { this->_3DCommandSubOpcode = 0x15; }
};

template <uint32_t G> struct T3DSTATE_PUSH_CONSTANT_ALLOC_PS : T3DSTATE_PUSH_CONSTANT_ALLOC_VS<G> {
    T3DSTATE_PUSH_CONSTANT_ALLOC_PS() { this->_3DCommandSubOpcode = 0x16; }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_URB_VS_BODY: start in 8 KB, size in 512 bits less one
template <uint32_t G> struct T3DSTATE_URB_VS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t VSURBStartingAddress = 0;
    uint32_t VSURBEntryAllocationSize = 0;
    uint32_t VSNumberofURBEntries = 0;
    void pack(uint32_t* dw) const { pk::urb_cmd(dw, 0x30, DWordLength, VSURBStartingAddress, VSURBEntryAllocationSize, VSNumberofURBEntries); }
};

template <uint32_t G> struct T3DSTATE_URB_HS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t HSURBStartingAddress = 0;
    uint32_t HSURBEntryAllocationSize = 0;
    uint32_t HSNumberofURBEntries = 0;
    void pack(uint32_t* dw) const { pk::urb_cmd(dw, 0x31, DWordLength, HSURBStartingAddress, HSURBEntryAllocationSize, HSNumberofURBEntries); }
};

template <uint32_t G> struct T3DSTATE_URB_DS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t DSURBStartingAddress = 0;
    uint32_t DSURBEntryAllocationSize = 0;
    uint32_t DSNumberofURBEntries = 0;
    void pack(uint32_t* dw) const { pk::urb_cmd(dw, 0x32, DWordLength, DSURBStartingAddress, DSURBEntryAllocationSize, DSNumberofURBEntries); }
};

template <uint32_t G> struct T3DSTATE_URB_GS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t GSURBStartingAddress = 0;
    uint32_t GSURBEntryAllocationSize = 0;
    uint32_t GSNumberofURBEntries = 0;
    void pack(uint32_t* dw) const { pk::urb_cmd(dw, 0x33, DWordLength, GSURBStartingAddress, GSURBEntryAllocationSize, GSNumberofURBEntries); }
};

// SKL/BDW/ICL vol 2d 3DSTATE_CONSTANT(Body): read lengths in 256 bits, buffer addresses. SKL text has buffer 0 reserved, KBL not.
template <uint32_t G> struct T3DSTATE_CONSTANT_BODY {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 10;
    uint32_t ReadLength[4] = {};
    uint64_t Buffer[4] = {};

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = static_cast<uint32_t>(u(ReadLength[1], 16, 31) | u(ReadLength[0], 0, 15));
        dw[1] = static_cast<uint32_t>(u(ReadLength[3], 16, 31) | u(ReadLength[2], 0, 15));
        for (uint32_t i = 0; i < 4; ++i) put64(dw + 2 + 2 * i, a(Buffer[i], 5, 63));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a: MOCS for all buffers of the stage
template <uint32_t G> struct T3DSTATE_CONSTANT_VS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 11, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t _3DCommandSubOpcode = 0x15;
    uint32_t MOCS = 0;
    T3DSTATE_CONSTANT_BODY<G> ConstantBody;

    void pack(uint32_t* dw) const {
        dw[0] = static_cast<uint32_t>(pk::gfxpipe(3, 0, _3DCommandSubOpcode, DWordLength) | pk::u(MOCS, 8, 14));
        ConstantBody.pack(dw + 1);
    }
};

template <uint32_t G> struct T3DSTATE_CONSTANT_HS : T3DSTATE_CONSTANT_VS<G> {
    T3DSTATE_CONSTANT_HS() { this->_3DCommandSubOpcode = 0x19; }
};

template <uint32_t G> struct T3DSTATE_CONSTANT_DS : T3DSTATE_CONSTANT_VS<G> {
    T3DSTATE_CONSTANT_DS() { this->_3DCommandSubOpcode = 0x1a; }
};

template <uint32_t G> struct T3DSTATE_CONSTANT_GS : T3DSTATE_CONSTANT_VS<G> {
    T3DSTATE_CONSTANT_GS() { this->_3DCommandSubOpcode = 0x16; }
};

template <uint32_t G> struct T3DSTATE_CONSTANT_PS : T3DSTATE_CONSTANT_VS<G> {
    T3DSTATE_CONSTANT_PS() { this->_3DCommandSubOpcode = 0x17; }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a
template <uint32_t G> struct T3DSTATE_DRAWING_RECTANGLE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 4, kBias = 2;
    static constexpr uint32_t Legacy = 0, Core0Enabled = 1, Core1Enabled = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t CoreModeSelect = Legacy;
    uint32_t ClippedDrawingRectangleYMin = 0, ClippedDrawingRectangleXMin = 0;
    uint32_t ClippedDrawingRectangleYMax = 0, ClippedDrawingRectangleXMax = 0;
    int32_t DrawingRectangleOriginY = 0, DrawingRectangleOriginX = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = static_cast<uint32_t>(gfxpipe(3, 1, 0, DWordLength) | u(CoreModeSelect, 14, 15));
        dw[1] = static_cast<uint32_t>(u(ClippedDrawingRectangleYMin, 16, 31) | u(ClippedDrawingRectangleXMin, 0, 15));
        dw[2] = static_cast<uint32_t>(u(ClippedDrawingRectangleYMax, 16, 31) | u(ClippedDrawingRectangleXMax, 0, 15));
        dw[3] = static_cast<uint32_t>(s(DrawingRectangleOriginY, 16, 31) | s(DrawingRectangleOriginX, 0, 15));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a
template <uint32_t G> struct T3DSTATE_POLY_STIPPLE_OFFSET {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t PolygonStippleXOffset = 0, PolygonStippleYOffset = 0;
    void pack(uint32_t* dw) const {
        pk::ptr_cmd(dw, 1, 0x06, DWordLength, static_cast<uint32_t>(pk::u(PolygonStippleXOffset, 8, 12) | pk::u(PolygonStippleYOffset, 0, 4)));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a
template <uint32_t G> struct T3DSTATE_POLY_STIPPLE_PATTERN {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 33, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t PatternRow[32] = {};
    void pack(uint32_t* dw) const {
        dw[0] = pk::gfxpipe(3, 1, 0x07, DWordLength);
        for (uint32_t i = 0; i < 32; ++i) dw[1 + i] = PatternRow[i];
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a
template <uint32_t G> struct T3DSTATE_LINE_STIPPLE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 3, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    bool ModifyEnableCurrentRepeatCounterCurrentStippleIndex = false;
    uint32_t CurrentRepeatCounter = 0;
    uint32_t CurrentStippleIndex = 0;
    uint32_t LineStipplePattern = 0;
    float LineStippleInverseRepeatCount = 0.0f; // U1.16
    uint32_t LineStippleRepeatCount = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 1, 0x08, DWordLength);
        dw[1] = static_cast<uint32_t>(u(ModifyEnableCurrentRepeatCounterCurrentStippleIndex, 31, 31) | u(CurrentRepeatCounter, 21, 29) |
                                      u(CurrentStippleIndex, 16, 19) | u(LineStipplePattern, 0, 15));
        dw[2] = static_cast<uint32_t>(uf(LineStippleInverseRepeatCount, 15, 31, 16) | u(LineStippleRepeatCount, 0, 8));
    }
};

// SKL vol 2a, BDW vol 2b (3DSTATE_AA_LINE_PARAMS), ICL vol 2a; all U0.8
template <uint32_t G> struct T3DSTATE_AA_LINE_PARAMETERS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 3, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    float AAPointCoverageBias = 0.0f, AACoverageBias = 0.0f, AAPointCoverageSlope = 0.0f, AACoverageSlope = 0.0f;
    float AAPointCoverageEndCapBias = 0.0f, AACoverageEndCapBias = 0.0f;
    float AAPointCoverageEndCapSlope = 0.0f, AACoverageEndCapSlope = 0.0f;

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 1, 0x0a, DWordLength);
        dw[1] = static_cast<uint32_t>(uf(AAPointCoverageBias, 24, 31, 8) | uf(AACoverageBias, 16, 23, 8) |
                                      uf(AAPointCoverageSlope, 8, 15, 8) | uf(AACoverageSlope, 0, 7, 8));
        dw[2] = static_cast<uint32_t>(uf(AAPointCoverageEndCapBias, 24, 31, 8) | uf(AACoverageEndCapBias, 16, 23, 8) |
                                      uf(AAPointCoverageEndCapSlope, 8, 15, 8) | uf(AACoverageEndCapSlope, 0, 7, 8));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_SAMPLE_MASK_BODY
template <uint32_t G> struct T3DSTATE_SAMPLE_MASK {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t SampleMask = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x18, DWordLength, static_cast<uint32_t>(pk::u(SampleMask, 0, 15))); }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a: offsets U0.4 from the upper left corner; 16x is SKL+
template <uint32_t G> struct T3DSTATE_SAMPLE_PATTERN {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 9, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    float _16xSample0XOffset = 0, _16xSample0YOffset = 0, _16xSample1XOffset = 0, _16xSample1YOffset = 0;
    float _16xSample2XOffset = 0, _16xSample2YOffset = 0, _16xSample3XOffset = 0, _16xSample3YOffset = 0;
    float _16xSample4XOffset = 0, _16xSample4YOffset = 0, _16xSample5XOffset = 0, _16xSample5YOffset = 0;
    float _16xSample6XOffset = 0, _16xSample6YOffset = 0, _16xSample7XOffset = 0, _16xSample7YOffset = 0;
    float _16xSample8XOffset = 0, _16xSample8YOffset = 0, _16xSample9XOffset = 0, _16xSample9YOffset = 0;
    float _16xSample10XOffset = 0, _16xSample10YOffset = 0, _16xSample11XOffset = 0, _16xSample11YOffset = 0;
    float _16xSample12XOffset = 0, _16xSample12YOffset = 0, _16xSample13XOffset = 0, _16xSample13YOffset = 0;
    float _16xSample14XOffset = 0, _16xSample14YOffset = 0, _16xSample15XOffset = 0, _16xSample15YOffset = 0;
    float _8xSample0XOffset = 0, _8xSample0YOffset = 0, _8xSample1XOffset = 0, _8xSample1YOffset = 0;
    float _8xSample2XOffset = 0, _8xSample2YOffset = 0, _8xSample3XOffset = 0, _8xSample3YOffset = 0;
    float _8xSample4XOffset = 0, _8xSample4YOffset = 0, _8xSample5XOffset = 0, _8xSample5YOffset = 0;
    float _8xSample6XOffset = 0, _8xSample6YOffset = 0, _8xSample7XOffset = 0, _8xSample7YOffset = 0;
    float _4xSample0XOffset = 0, _4xSample0YOffset = 0, _4xSample1XOffset = 0, _4xSample1YOffset = 0;
    float _4xSample2XOffset = 0, _4xSample2YOffset = 0, _4xSample3XOffset = 0, _4xSample3YOffset = 0;
    float _2xSample0XOffset = 0, _2xSample0YOffset = 0, _2xSample1XOffset = 0, _2xSample1YOffset = 0;
    float _1xSample0XOffset = 0, _1xSample0YOffset = 0;

    void pack(uint32_t* dw) const {
        // four samples a dword, the highest one in the top byte, X above Y
        const auto q = [](float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3) {
            using pk::uf;
            return static_cast<uint32_t>(uf(x3, 28, 31, 4) | uf(y3, 24, 27, 4) | uf(x2, 20, 23, 4) | uf(y2, 16, 19, 4) |
                                         uf(x1, 12, 15, 4) | uf(y1, 8, 11, 4) | uf(x0, 4, 7, 4) | uf(y0, 0, 3, 4));
        };
        dw[0] = pk::gfxpipe(3, 1, 0x1c, DWordLength);
        dw[1] = dw[2] = dw[3] = dw[4] = 0;
        if constexpr (G >= 90) {
            dw[1] = q(_16xSample0XOffset, _16xSample0YOffset, _16xSample1XOffset, _16xSample1YOffset, _16xSample2XOffset,
                      _16xSample2YOffset, _16xSample3XOffset, _16xSample3YOffset);
            dw[2] = q(_16xSample4XOffset, _16xSample4YOffset, _16xSample5XOffset, _16xSample5YOffset, _16xSample6XOffset,
                      _16xSample6YOffset, _16xSample7XOffset, _16xSample7YOffset);
            dw[3] = q(_16xSample8XOffset, _16xSample8YOffset, _16xSample9XOffset, _16xSample9YOffset, _16xSample10XOffset,
                      _16xSample10YOffset, _16xSample11XOffset, _16xSample11YOffset);
            dw[4] = q(_16xSample12XOffset, _16xSample12YOffset, _16xSample13XOffset, _16xSample13YOffset, _16xSample14XOffset,
                      _16xSample14YOffset, _16xSample15XOffset, _16xSample15YOffset);
        }
        dw[5] = q(_8xSample4XOffset, _8xSample4YOffset, _8xSample5XOffset, _8xSample5YOffset, _8xSample6XOffset, _8xSample6YOffset,
                  _8xSample7XOffset, _8xSample7YOffset);
        dw[6] = q(_8xSample0XOffset, _8xSample0YOffset, _8xSample1XOffset, _8xSample1YOffset, _8xSample2XOffset, _8xSample2YOffset,
                  _8xSample3XOffset, _8xSample3YOffset);
        dw[7] = q(_4xSample0XOffset, _4xSample0YOffset, _4xSample1XOffset, _4xSample1YOffset, _4xSample2XOffset, _4xSample2YOffset,
                  _4xSample3XOffset, _4xSample3YOffset);
        dw[8] = q(_2xSample0XOffset, _2xSample0YOffset, _2xSample1XOffset, _2xSample1YOffset, _1xSample0XOffset, _1xSample0YOffset, 0, 0);
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_MULTISAMPLE_BODY: samples as log2
template <uint32_t G> struct T3DSTATE_MULTISAMPLE {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    static constexpr uint32_t CENTER = 0, UL_CORNER = 1;
    uint32_t DWordLength = kLength - kBias;
    bool PixelPositionOffsetEnable = false;
    uint32_t PixelLocation = CENTER;
    uint32_t NumberofMultisamples = 0;
    void pack(uint32_t* dw) const {
        using namespace pk;
        ptr_cmd(dw, 0, 0x0d, DWordLength,
                static_cast<uint32_t>(u(PixelPositionOffsetEnable, 5, 5) | u(PixelLocation, 4, 4) | u(NumberofMultisamples, 1, 3)));
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_CLEAR_PARAMS_BODY
template <uint32_t G> struct T3DSTATE_CLEAR_PARAMS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 3, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    float DepthClearValue = 0.0f;
    bool DepthClearValueValid = false;
    void pack(uint32_t* dw) const {
        dw[0] = pk::gfxpipe(3, 0, 0x04, DWordLength);
        dw[1] = static_cast<uint32_t>(pk::f(DepthClearValue, 0)), dw[2] = DepthClearValueValid;
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_WM_CHROMAKEY_BODY
template <uint32_t G> struct T3DSTATE_WM_CHROMAKEY {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    bool ChromaKeyKillEnable = false;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x4c, DWordLength, static_cast<uint32_t>(ChromaKeyKillEnable) << 31); }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a: single dword, no length field
template <uint32_t G> struct T3DSTATE_VF_STATISTICS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 1, kBias = 1;
    bool StatisticsEnable = false;
    void pack(uint32_t* dw) const { dw[0] = pk::gfxpipe(1, 0, 0x0b, StatisticsEnable); }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_INDEX_BUFFER_BODY
template <uint32_t G> struct T3DSTATE_INDEX_BUFFER {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 5, kBias = 2;
    static constexpr uint32_t INDEX_BYTE = 0, INDEX_WORD = 1, INDEX_DWORD = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t IndexFormat = INDEX_BYTE;
    uint32_t MOCS = 0;
    uint64_t BufferStartingAddress = 0;
    uint32_t BufferSize = 0; // bytes

    void pack(uint32_t* dw) const {
        using namespace pk;
        dw[0] = gfxpipe(3, 0, 0x0a, DWordLength);
        dw[1] = static_cast<uint32_t>(u(IndexFormat, 8, 9) | u(MOCS, 0, 6));
        put64(dw + 2, BufferStartingAddress);
        dw[4] = BufferSize;
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2a; SKL adds sequential cut and component packing, ICL the VertexID offset
template <uint32_t G> struct T3DSTATE_VF {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    bool VertexIDOffsetEnable = false;
    bool SequentialDrawCutIndexEnable = false;
    bool ComponentPackingEnable = false;
    bool IndexedDrawCutIndexEnable = false;
    uint32_t CutIndex = 0;

    void pack(uint32_t* dw) const {
        using namespace pk;
        uint64_t v = gfxpipe(3, 0, 0x0c, DWordLength) | u(IndexedDrawCutIndexEnable, 8, 8);
        if constexpr (G >= 90) v |= u(SequentialDrawCutIndexEnable, 10, 10) | u(ComponentPackingEnable, 9, 9);
        if constexpr (G >= 110) v |= u(VertexIDOffsetEnable, 11, 11);
        dw[0] = static_cast<uint32_t>(v), dw[1] = CutIndex;
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_VF_TOPOLOGY_BODY
template <uint32_t G> struct T3DSTATE_VF_TOPOLOGY {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    uint32_t PrimitiveTopologyType = 0;
    void pack(uint32_t* dw) const { pk::ptr_cmd(dw, 0, 0x4b, DWordLength, static_cast<uint32_t>(pk::u(PrimitiveTopologyType, 0, 5))); }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_VF_INSTANCING_BODY
template <uint32_t G> struct T3DSTATE_VF_INSTANCING {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 3, kBias = 2;
    uint32_t DWordLength = kLength - kBias;
    bool InstancingEnable = false;
    uint32_t VertexElementIndex = 0;
    uint32_t InstanceDataStepRate = 0;
    void pack(uint32_t* dw) const {
        using namespace pk;
        ptr_cmd(dw, 0, 0x49, DWordLength, static_cast<uint32_t>(u(InstancingEnable, 8, 8) | u(VertexElementIndex, 0, 5)));
        dw[2] = InstanceDataStepRate;
    }
};

// SKL vol 2a, BDW vol 2b, ICL vol 2d 3DSTATE_VF_SGVS_BODY: element offsets in 128 bits
template <uint32_t G> struct T3DSTATE_VF_SGVS {
    static_assert(kGen<G>);
    static constexpr uint32_t kLength = 2, kBias = 2;
    static constexpr uint32_t COMP_0 = 0, COMP_1 = 1, COMP_2 = 2, COMP_3 = 3;
    uint32_t DWordLength = kLength - kBias;
    bool InstanceIDEnable = false;
    uint32_t InstanceIDComponentNumber = COMP_0;
    uint32_t InstanceIDElementOffset = 0;
    bool VertexIDEnable = false;
    uint32_t VertexIDComponentNumber = COMP_0;
    uint32_t VertexIDElementOffset = 0;
    void pack(uint32_t* dw) const {
        using namespace pk;
        ptr_cmd(dw, 0, 0x4a, DWordLength,
                static_cast<uint32_t>(u(InstanceIDEnable, 31, 31) | u(InstanceIDComponentNumber, 29, 30) | u(InstanceIDElementOffset, 16, 21) |
                                      u(VertexIDEnable, 15, 15) | u(VertexIDComponentNumber, 13, 14) | u(VertexIDElementOffset, 0, 5)));
    }
};

} // namespace fb::gen8::gx
