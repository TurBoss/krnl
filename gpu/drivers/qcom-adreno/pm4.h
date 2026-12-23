// Qualcomm Adreno 7xx command processor packets (PM4 type 4 register writes and type 7 opcodes)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "common/vec.h"

// Packet layout after freedreno's adreno_pm4.xml and Linux adreno_gpu.h (PKT4/PKT7): both carry an odd parity bit
// for the count and for the register or opcode field.
namespace fb::adreno::pm4 {

constexpr uint32_t kType4 = 4u << 28;
constexpr uint32_t kType7 = 7u << 28;
constexpr uint32_t kType4MaxCount = 0x7f;
constexpr uint32_t kType7MaxCount = 0x3fff;
constexpr uint32_t kRegMask = 0x3ffff;

// 1 when the number of set bits is even, so that value and parity bit together hold an odd number of ones
constexpr uint32_t odd_parity(uint32_t v) { return (__builtin_popcount(v) & 1u) ^ 1u; }

constexpr uint32_t type4(uint32_t reg, uint32_t count) {
    return kType4 | (count & kType4MaxCount) | (odd_parity(count & kType4MaxCount) << 7) |
           ((reg & kRegMask) << 8) | (odd_parity(reg & kRegMask) << 27);
}

constexpr uint32_t type7(uint32_t opcode, uint32_t count) {
    return kType7 | (count & kType7MaxCount) | (odd_parity(count & kType7MaxCount) << 15) |
           ((opcode & 0x7fu) << 16) | (odd_parity(opcode & 0x7fu) << 23);
}

// Type 7 opcodes (adreno_pm4.xml enum adreno_pm4_type3_packets, a7xx values)
enum Op : uint8_t {
    kNop = 0x10,
    kWaitMemWrites = 0x12,
    kWaitForMe = 0x13,
    kWaitTimestamp = 0x14,
    kThreadControl = 0x17,
    kResetContextState = 0x1f,
    kWaitForIdle = 0x26,
    kLoadState6Geom = 0x32,
    kExecCs = 0x33,
    kLoadState6Frag = 0x34,
    kLoadState6 = 0x36,
    kDrawIndxOffset = 0x38,
    kWaitRegMem = 0x3c,
    kMemWrite = 0x3d,
    kRegToMem = 0x3e,
    kIndirectBuffer = 0x3f,
    kMemToReg = 0x42,
    kSetDrawState = 0x43,
    kEventWrite7 = 0x46,
    kMeInit = 0x48,
    kSmmuTableUpdate = 0x53,
    kSetProtectedMode = 0x5f,
    kWhereAmI = 0x62,
    kSetMode = 0x63,
    kSetMarker = 0x65,
    kSkipIb2EnableGlobal = 0x1d,
    kBlit = 0x2c,
    kSkipIb2EnableLocal = 0x23,
    kSetVisibilityOverride = 0x64,
    kSetSecureMode = 0x66,
    kContextSwitchYield = 0x6b,
};

// CP_EVENT_WRITE7 events (vgt_event_type, a7xx values)
enum Event : uint8_t {
    kCacheFlushTs = 0x04,
    kRbDoneTs = 0x16,
    kCcuInvalidateDepth = 0x18,
    kCcuInvalidateColor = 0x19,
    kCcuCleanDepth = 0x20,
    kCcuCleanColor = 0x21,
    kLrzCacheFlush = 0x26,
    kCacheClean = 0x31,
    kCacheInvalidate7 = 0x33,
    kDebugLabel = 0x3f,
};

// CP_EVENT_WRITE7 dword 0
constexpr uint32_t kEvWriteEnabled = 1u << 27;
constexpr uint32_t kEvIrq = 1u << 31;
constexpr uint32_t kEvSrcUser32 = 0u << 20;

// CP_THREAD_CONTROL
constexpr uint32_t kThreadBr = 1, kThreadBv = 2, kThreadBoth = 3;
constexpr uint32_t kThreadConcurrentBinDisable = 1u << 27;
constexpr uint32_t kThreadSync = 1u << 31;

// CP_RESET_CONTEXT_STATE
constexpr uint32_t kResetOnChipTs = 1u << 0;
constexpr uint32_t kResetResourceTable = 1u << 1;
constexpr uint32_t kResetBvBrCounter = 1u << 2;
constexpr uint32_t kResetGlobalLocalTs = 1u << 3;

// CP_WAIT_REG_MEM dword 0: compare function, poll a register (0) or memory (1)
constexpr uint32_t kWaitEq = 3, kWaitGe = 5;
constexpr uint32_t kWaitPollMemory = 1u << 4;

// CP_REG_TO_MEM dword 0
constexpr uint32_t reg_to_mem(uint32_t reg, uint32_t count, bool is64) {
    return (reg & kRegMask) | ((count & 0xfffu) << 18) | (is64 ? 1u << 30 : 0u);
}

constexpr uint32_t kIbSizeMask = 0xfffff; // CP_INDIRECT_BUFFER dword 2: size in dwords

// CP_LOAD_STATE6 dword 0 (adreno_pm4.xml): destination offset, state type, source, block, units
enum StateType : uint8_t { kStShader = 0, kStConstants = 1, kStUbo = 2, kStUav = 3 };
enum StateSrc : uint8_t { kSsDirect = 0, kSsBindless = 1, kSsIndirect = 2 };
enum StateBlock : uint8_t {
    kSbVsTex = 0x0, kSbHsTex = 0x1, kSbDsTex = 0x2, kSbGsTex = 0x3, kSbFsTex = 0x4, kSbCsTex = 0x5,
    kSbVsShader = 0x8, kSbHsShader = 0x9, kSbDsShader = 0xa, kSbGsShader = 0xb,
    kSbFsShader = 0xc, kSbCsShader = 0xd, kSbUav = 0xe, kSbCsUav = 0xf,
};
constexpr uint32_t load_state6(uint32_t dst_off, StateType t, StateSrc src, StateBlock b, uint32_t units) {
    return (dst_off & 0x3fffu) | uint32_t(t) << 14 | uint32_t(src) << 16 | uint32_t(b) << 18 | (units & 0x3ffu) << 22;
}

// CP_SET_MARKER render modes (a6xx_marker)
constexpr uint32_t kRmDirectRender = 1;
constexpr uint32_t kRmCompute = 8;
constexpr uint32_t kRmBlit2dScale = 12;
// CP_BLIT operations (cp_blit_cmd)
constexpr uint32_t kBlitOpScale = 3;

// Appends packets to an IB; ok turns false at the first failed allocation
struct Writer {
    usr::Vec<uint32_t>& v;
    bool ok = true;
    void put(uint32_t w) { ok = ok && v.push(w); }
    void reg(uint32_t r, uint32_t val) { put(type4(r, 1)), put(val); }
    void reg64(uint32_t r, uint64_t val) {
        put(type4(r, 2)), put(static_cast<uint32_t>(val)), put(static_cast<uint32_t>(val >> 32));
    }
    void pkt(uint32_t op, uint32_t n) { put(type7(op, n)); }
    void event(uint32_t ev) { pkt(kEventWrite7, 1), put(ev); }
};

// Decoded header, for checks of command streams and hang reports
struct Header {
    uint32_t type = 0;  // 4, 7, or 0 when invalid
    uint32_t count = 0; // payload dwords
    uint32_t reg = 0;   // type 4
    uint32_t op = 0;    // type 7
    bool parity_ok = false;
};

constexpr Header decode(uint32_t w) {
    Header h{};
    const uint32_t t = w >> 28;
    if (t == 4) {
        h.type = 4, h.count = w & kType4MaxCount, h.reg = (w >> 8) & kRegMask;
        h.parity_ok = ((w >> 7) & 1u) == odd_parity(h.count) && ((w >> 27) & 1u) == odd_parity(h.reg);
    } else if (t == 7 && ((w >> 24) & 0xfu) == 0 && ((w >> 14) & 1u) == 0) {
        h.type = 7, h.count = w & kType7MaxCount, h.op = (w >> 16) & 0x7fu;
        h.parity_ok = ((w >> 15) & 1u) == odd_parity(h.count) && ((w >> 23) & 1u) == odd_parity(h.op);
    }
    return h;
}

} // namespace fb::adreno::pm4
