// Apple Silicon AGX (G13-G17) GPU chip table, MMIO registers, and firmware queue structures
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"

namespace fb::apple_agx {

enum class Gen : uint8_t {
    kUnknown = 0,
    kG13     = 13, // Apple M1 family
    kG14     = 14, // Apple M2 family
    kG15     = 15, // Apple M3 family
    kG16     = 16, // Apple M4 family
    kG17     = 17, // Apple M5 family
};

constexpr const char* gen_name(Gen gen) {
    switch (gen) {
    case Gen::kG13: return "G13";
    case Gen::kG14: return "G14";
    case Gen::kG15: return "G15";
    case Gen::kG16: return "G16";
    case Gen::kG17: return "G17";
    case Gen::kUnknown: break;
    }
    return "unknown";
}

enum class Variant : uint8_t {
    kG = 0, // Base  (t8103 / t8112 / t8122 / t8132 / t8142)
    kS = 1, // Pro   (t6000 / t6020 / t6030 / t6040 / t6050)
    kC = 2, // Max   (t6001 / t6021 / t6031 / t6034 / t6041 / t6051)
    kD = 3, // Ultra (t6002 / t6022)
};

// Architectural GPU capability flags for Apple AGX generations
using ChipCaps = uint32_t;
constexpr ChipCaps kCapNone           = 0u;
constexpr ChipCaps kCapDynamicCaching = 1u << 0; // Hardware dynamic register/SLC caching (G15+)
constexpr ChipCaps kCapHwRayTracing   = 1u << 1; // Hardware BVH / ray-intersection acceleration (G15+)
constexpr ChipCaps kCapMeshShaders    = 1u << 2; // Hardware object / mesh shader pipeline (G15+)
constexpr ChipCaps kCapUat48Bit       = 1u << 3; // Extended 48-bit UAT GPU virtual addressing (G15+)

constexpr ChipCaps kCapsG13 = kCapNone;
constexpr ChipCaps kCapsG14 = kCapNone;
constexpr ChipCaps kCapsG15 = kCapDynamicCaching | kCapHwRayTracing | kCapMeshShaders | kCapUat48Bit;
constexpr ChipCaps kCapsG16 = kCapsG15;
constexpr ChipCaps kCapsG17 = kCapsG15;

// Hardware & UAT configuration for each supported Apple AGX SoC
struct ChipInfo {
    const char* compat;
    const char* soc_name;
    const char* gpu_name;
    Gen         gen;
    Variant     variant;
    uint8_t     max_cores;
    uint8_t     clusters;
    uint8_t     dies;
    uint8_t     uat_va_bits;
    uint16_t    ttbat_contexts;
    uint16_t    max_freq_mhz;
    uint32_t    page_bytes;
    ChipCaps    caps;
};

constexpr bool has_cap(const ChipInfo& chip, ChipCaps cap) {
    return (chip.caps & cap) == cap;
}

inline constexpr ChipInfo kChipTable[] = {
    // G13 (M1 family)
    {"apple,agx-t8103", "M1",         "G13G", Gen::kG13, Variant::kG,  8u, 1u, 1u, 40u, 64u, 1278u, 16384u, kCapsG13},
    {"apple,agx-t6000", "M1 Pro",     "G13S", Gen::kG13, Variant::kS, 16u, 2u, 1u, 40u, 64u, 1296u, 16384u, kCapsG13},
    {"apple,agx-t6001", "M1 Max",     "G13C", Gen::kG13, Variant::kC, 32u, 4u, 1u, 40u, 64u, 1296u, 16384u, kCapsG13},
    {"apple,agx-t6002", "M1 Ultra",   "G13D", Gen::kG13, Variant::kD, 64u, 8u, 2u, 40u, 64u, 1296u, 16384u, kCapsG13},
    // G14 (M2 family)
    {"apple,agx-t8112", "M2",         "G14G", Gen::kG14, Variant::kG, 10u, 1u, 1u, 40u, 64u, 1398u, 16384u, kCapsG14},
    {"apple,agx-t6020", "M2 Pro",     "G14S", Gen::kG14, Variant::kS, 19u, 2u, 1u, 40u, 64u, 1398u, 16384u, kCapsG14},
    {"apple,agx-t6021", "M2 Max",     "G14C", Gen::kG14, Variant::kC, 38u, 4u, 1u, 40u, 64u, 1398u, 16384u, kCapsG14},
    {"apple,agx-t6022", "M2 Ultra",   "G14D", Gen::kG14, Variant::kD, 76u, 8u, 2u, 40u, 64u, 1398u, 16384u, kCapsG14},
    // G15 (M3 family)
    {"apple,agx-t8122", "M3",         "G15G", Gen::kG15, Variant::kG, 10u, 1u, 1u, 48u, 64u, 1380u, 16384u, kCapsG15},
    {"apple,agx-t6030", "M3 Pro",     "G15S", Gen::kG15, Variant::kS, 18u, 2u, 1u, 48u, 64u, 1380u, 16384u, kCapsG15},
    {"apple,agx-t6031", "M3 Max",     "G15C", Gen::kG15, Variant::kC, 40u, 4u, 1u, 48u, 64u, 1380u, 16384u, kCapsG15},
    {"apple,agx-t6034", "M3 Max 30c", "G15C", Gen::kG15, Variant::kC, 30u, 3u, 1u, 48u, 64u, 1380u, 16384u, kCapsG15},
    // G16 (M4 family)
    {"apple,agx-t8132", "M4",         "G16G", Gen::kG16, Variant::kG, 10u, 1u, 1u, 48u, 64u, 1470u, 16384u, kCapsG16},
    {"apple,agx-t6040", "M4 Pro",     "G16S", Gen::kG16, Variant::kS, 20u, 2u, 1u, 48u, 64u, 1578u, 16384u, kCapsG16},
    {"apple,agx-t6041", "M4 Max",     "G16C", Gen::kG16, Variant::kC, 40u, 4u, 1u, 48u, 64u, 1578u, 16384u, kCapsG16},
    // G17 (M5 family)
    {"apple,agx-t8142", "M5",         "G17G", Gen::kG17, Variant::kG, 10u, 1u, 1u, 48u, 64u, 1600u, 16384u, kCapsG17},
    {"apple,agx-t6050", "M5 Pro",     "G17S", Gen::kG17, Variant::kS, 20u, 2u, 1u, 48u, 64u, 1650u, 16384u, kCapsG17},
    {"apple,agx-t6051", "M5 Max",     "G17C", Gen::kG17, Variant::kC, 40u, 4u, 1u, 48u, 64u, 1650u, 16384u, kCapsG17},
};

inline bool compat_eq(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a++ != *b++) return false;
    }
    return *a == '\0' && *b == '\0';
}

inline const ChipInfo* lookup_chip(const char* compat) {
    if (!compat || compat[0] == '\0') return nullptr;
    for (const auto& entry : kChipTable) {
        if (compat_eq(compat, entry.compat)) return &entry;
    }
    return nullptr;
}

// --- ASC / M3 (Apple Silicon Coprocessor) Mailbox & CPU Control MMIO Registers ---
// ASC v4 register layout (M1/M2: apple,asc-mailbox-v4)
constexpr uint32_t kRegAscCpuControl = 0x0044u; // Coprocessor CPU run control
constexpr uint32_t kAscCpuCtrlStart  = 1u << 4;

constexpr uint32_t kRegAscA2iControl = 0x0110u; // AP -> GPU ASC FIFO status
constexpr uint32_t kRegAscI2aControl = 0x0114u; // GPU ASC -> AP FIFO status
constexpr uint32_t kAscMboxFull      = 1u << 16;
constexpr uint32_t kAscMboxEmpty     = 1u << 17;

constexpr uint32_t kRegAscA2iSend0   = 0x0800u; // 64-bit AP -> ASC payload
constexpr uint32_t kRegAscA2iSend1   = 0x0808u; // 64-bit endpoint (commits send)
constexpr uint32_t kRegAscI2aRecv0   = 0x0830u; // 64-bit ASC -> AP payload
constexpr uint32_t kRegAscI2aRecv1   = 0x0838u; // 64-bit endpoint (pops FIFO)
constexpr uint32_t kAscMinMmioBytes  = 0x0840u;

// M3+ compact mailbox layout (M3/M4/M5: apple,m3-mailbox-v2)
constexpr uint32_t kRegM3A2iControl  = 0x0050u; // AP -> GPU M3 compact FIFO status
constexpr uint32_t kRegM3I2aControl  = 0x0054u; // GPU -> AP M3 compact FIFO status
constexpr uint32_t kRegM3A2iSend0    = 0x0060u; // 64-bit AP -> IOP payload
constexpr uint32_t kRegM3A2iSend1    = 0x0068u; // 64-bit endpoint (commits send)
constexpr uint32_t kRegM3I2aRecv0    = 0x0070u; // 64-bit IOP -> AP payload
constexpr uint32_t kRegM3I2aRecv1    = 0x0078u; // 64-bit endpoint (pops FIFO)
constexpr uint32_t kM3MinMmioBytes   = 0x0080u;

enum class MboxKind : uint8_t {
    kAscV4 = 0, // apple,asc-mailbox-v4 (M1/M2)
    kM3V2  = 1, // apple,m3-mailbox-v2 (M3/M4/M5 compact)
};

struct MboxRegs {
    uint32_t a2i_ctrl;
    uint32_t i2a_ctrl;
    uint32_t a2i_send0;
    uint32_t a2i_send1;
    uint32_t i2a_recv0;
    uint32_t i2a_recv1;
    uint32_t min_mmio_bytes;
};

inline constexpr MboxRegs kAscV4Regs{
    kRegAscA2iControl, kRegAscI2aControl, kRegAscA2iSend0, kRegAscA2iSend1,
    kRegAscI2aRecv0, kRegAscI2aRecv1, kAscMinMmioBytes,
};
inline constexpr MboxRegs kM3V2Regs{
    kRegM3A2iControl, kRegM3I2aControl, kRegM3A2iSend0, kRegM3A2iSend1,
    kRegM3I2aRecv0, kRegM3I2aRecv1, kM3MinMmioBytes,
};

constexpr MboxRegs mbox_regs(MboxKind kind) {
    return kind == MboxKind::kM3V2 ? kM3V2Regs : kAscV4Regs;
}

inline MboxKind mbox_kind_from_compat(const char* compat) {
    return compat_eq(compat, "apple,m3-mailbox-v2") ? MboxKind::kM3V2 : MboxKind::kAscV4;
}

constexpr const char* mbox_kind_name(MboxKind kind) {
    return kind == MboxKind::kM3V2 ? "m3-v2" : "asc-v4";
}

// --- SGX / AGX UAT & GPU Control MMIO Registers ---
constexpr uint32_t kRegUatTtbBaseLo  = 0x0000u; // TTBAT physical base address [31:0]
constexpr uint32_t kRegUatTtbBaseHi  = 0x0004u; // TTBAT physical base address [63:32]
constexpr uint32_t kRegUatMmuConfig  = 0x0008u; // UAT MMU control & granule configuration
constexpr uint32_t kRegUatTlbFlush   = 0x0010u; // UAT TLB invalidation trigger & context selector
constexpr uint32_t kRegUatTlbStatus  = 0x0014u; // UAT TLB invalidation status (bit 0: busy)
constexpr uint32_t kRegFaultInfo     = 0x0020u; // UAT/GPU MMU fault status word
constexpr uint32_t kRegFaultAddrLo   = 0x0024u; // Faulting GPU VA [31:0]
constexpr uint32_t kRegFaultAddrHi   = 0x0028u; // Faulting GPU VA [63:32]
constexpr uint32_t kRegDoorbellBase  = 0x0080u; // Channel doorbell register array (stride 4)
constexpr uint32_t kRegDoorbellMax   = 32u;
constexpr uint32_t kRegCoreMaskLo    = 0x0100u; // Hardware-enabled shader core mask [31:0]
constexpr uint32_t kRegCoreMaskHi    = 0x0104u; // Hardware-enabled shader core mask [63:32]
constexpr uint32_t kRegGpuStatus     = 0x0108u; // GPU idle/busy/fault summary status

// UAT_MMU_CONFIG bit definitions
constexpr uint32_t kUatMmuEnable      = 1u << 0;
constexpr uint32_t kUatMmuGranule16K  = 1u << 1;
constexpr uint32_t kUatMmuTtbr1Enable = 1u << 2;

// UAT_TLB_FLUSH bit definitions
constexpr uint32_t kUatTlbFlushAll    = 1u << 0;
constexpr uint32_t kUatTlbFlushCtx    = 1u << 1;
constexpr uint32_t kUatTlbCtxShift    = 8u;
constexpr uint32_t kUatTlbCtxMask     = 0x3Fu;
constexpr uint32_t kUatTlbBusy        = 1u << 0;

// FAULT_INFO field extractors
constexpr bool     fault_valid(uint32_t info) { return (info & 1u) != 0u; }
constexpr bool     fault_is_write(uint32_t info) { return ((info >> 1) & 1u) != 0u; }
constexpr uint32_t fault_level(uint32_t info) { return (info >> 2) & 0x3u; }
constexpr uint32_t fault_context(uint32_t info) { return (info >> 8) & 0x3Fu; }
constexpr uint32_t fault_code(uint32_t info) { return (info >> 16) & 0xFFu; }

constexpr uint32_t doorbell_reg(uint32_t channel) {
    return kRegDoorbellBase + (channel & (kRegDoorbellMax - 1u)) * 4u;
}

// --- AGX Firmware ABI Version Constants & RTKit Endpoints ---
constexpr uint32_t kFwAbiUnknown = 0x000000u;
constexpr uint32_t kFwAbi12_3    = 0x0C0300u; // macOS 12.3 (G13 baseline)
constexpr uint32_t kFwAbi12_4    = 0x0C0400u; // macOS 12.4
constexpr uint32_t kFwAbi13_5    = 0x0D0500u; // macOS 13.5 (G13 + G14)
constexpr uint32_t kFwAbi14_0    = 0x0E0000u; // macOS 14.0 (G13-G15)
constexpr uint32_t kFwAbi15_0    = 0x0F0000u; // macOS 15.0 (G13-G16)
constexpr uint32_t kFwAbi16_0    = 0x100000u; // macOS 16.0 (G13-G17)

constexpr bool is_supported_fw_abi(uint32_t ver) {
    return ver == kFwAbi12_3 || ver == kFwAbi12_4 || ver == kFwAbi13_5 ||
           ver == kFwAbi14_0 || ver == kFwAbi15_0 || ver == kFwAbi16_0;
}

// RTKit endpoints exposed by AGX ASC firmware
constexpr uint8_t kEpMgmt       = 0x00u;
constexpr uint8_t kEpCrashlog   = 0x01u;
constexpr uint8_t kEpSyslog     = 0x02u;
constexpr uint8_t kEpIoreport   = 0x04u;
constexpr uint8_t kEpFwControl  = 0x20u; // Primary GPU work-queue doorbell & init channel
constexpr uint8_t kEpFwKtrace   = 0x21u;
constexpr uint8_t kEpFwStats    = 0x22u;

// RTKit management message types (msg0 bits [59:52])
constexpr uint8_t kRtkitHello          = 0x01u;
constexpr uint8_t kRtkitHelloAck       = 0x02u;
constexpr uint8_t kRtkitStartEp        = 0x05u;
constexpr uint8_t kRtkitIopPwrState    = 0x06u;
constexpr uint8_t kRtkitIopPwrStateAck = 0x07u;
constexpr uint8_t kRtkitEpMap          = 0x08u;

// AGX firmware control message types (on kEpFwControl)
constexpr uint8_t kFwMsgInitData  = 0x81u; // AP -> FW: pass InitData GPU VA
constexpr uint8_t kFwMsgDoorbell  = 0x83u; // AP -> FW: ring work-queue channel doorbell
constexpr uint8_t kFwMsgEvent     = 0x42u; // FW -> AP: completion / stamp notification
constexpr uint8_t kFwMsgFault     = 0x43u; // FW -> AP: GPU/UAT fault report
constexpr uint8_t kFwMsgHalt      = 0x44u; // FW -> AP: firmware halt

// --- Firmware Work-Queue Ring Descriptors, Stamps & Microsequences ---
enum class QueueType : uint32_t {
    kTa      = 0u, // Vertex / Tiling (TA) queue
    k3d      = 1u, // Fragment / 3D render queue
    kCompute = 2u, // Compute dispatch queue
};

// Hardware/firmware stamp synchronization counter (mapped in GPU VA space)
struct StampCounter {
    uint64_t gpu_va = 0u;
    uint32_t* cpu = nullptr;
    uint32_t submitted = 0u;

    uint32_t completed() const {
        if (!cpu) return 0u;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(cpu));
    }

    uint32_t next_value() {
        submitted += 0x100u; // AGX firmware increments stamps in 0x100 steps
        return submitted;
    }

    bool passed(uint32_t target) const {
        return static_cast<int32_t>(completed() - target) >= 0;
    }
};

// Encoded 8-byte work-queue ring entry (GPU VA of command control block + priority/flags)
constexpr uint32_t kWorkQueueEntryBytes = 8u;
constexpr uint32_t kWorkQueueRingEntries = 128u;
constexpr uint32_t kWorkQueueRingBytes = kWorkQueueEntryBytes * kWorkQueueRingEntries;

struct WorkQueueDesc {
    QueueType    type = QueueType::k3d;
    uint32_t     channel_id = 0u;
    uint32_t     capacity = kWorkQueueRingEntries; // power of two
    uint32_t     wptr = 0u;
    uint32_t     rptr = 0u;
    uint64_t     ring_gpu_va = 0u;
    uint8_t*     ring_cpu = nullptr;
    uint64_t     state_gpu_va = 0u; // [0..3]: rptr (FW written), [4..7]: wptr (AP written)
    uint8_t*     state_cpu = nullptr;
    StampCounter stamp{};

    bool ready() const {
        return ring_cpu != nullptr && state_cpu != nullptr && capacity != 0u && (capacity & (capacity - 1u)) == 0u;
    }

    uint32_t read_hw_rptr() {
        if (!state_cpu) return rptr;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        rptr = abi::rd_le32(state_cpu + 0u) & (capacity - 1u);
        return rptr;
    }

    bool push_command(uint64_t cmd_gpu_va) {
        if (!ready()) return false;
        const uint32_t mask = capacity - 1u;
        const uint32_t next_w = (wptr + 1u) & mask;
        if (next_w == read_hw_rptr()) return false;
        abi::wr_le64(ring_cpu + static_cast<size_t>(wptr) * kWorkQueueEntryBytes, cmd_gpu_va);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        wptr = next_w;
        abi::wr_le32(state_cpu + 4u, wptr);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        return true;
    }
};

// Microsequence opcodes executed by AGX ASC firmware for a GPU job submission
enum class MicroseqOp : uint32_t {
    kWaitForInterrupt = 0x01u,
    kTimestamp        = 0x05u,
    kStartTa          = 0x10u,
    kFinishTa         = 0x11u,
    kStart3d          = 0x20u,
    kFinish3d         = 0x21u,
    kStartCompute     = 0x30u,
    kFinishCompute    = 0x31u,
    kRetireStamp      = 0x40u,
    kEnd              = 0xFFu,
};

// Explicit little-endian microsequence command builder (zero struct aliasing)
struct MicroseqSubmit {
    uint64_t gpu_va = 0u;
    uint8_t* cpu = nullptr;
    uint32_t capacity = 0u;
    uint32_t size = 0u;

    void reset(uint64_t va, uint8_t* buf, uint32_t cap) {
        gpu_va = va;
        cpu = buf;
        capacity = cap;
        size = 0u;
    }

    bool emit_op(MicroseqOp op, uint64_t arg0 = 0u, uint32_t arg1 = 0u) {
        constexpr uint32_t kCmdBytes = 16u;
        if (!cpu || size + kCmdBytes > capacity) return false;
        abi::wr_le32(cpu + size + 0u, static_cast<uint32_t>(op));
        abi::wr_le32(cpu + size + 4u, arg1);
        abi::wr_le64(cpu + size + 8u, arg0);
        size += kCmdBytes;
        return true;
    }

    bool emit_retire_stamp(uint64_t stamp_va, uint32_t stamp_val) {
        return emit_op(MicroseqOp::kRetireStamp, stamp_va, stamp_val);
    }

    bool finalize() {
        if (!emit_op(MicroseqOp::kEnd)) return false;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        return true;
    }
};

} // namespace fb::apple_agx
