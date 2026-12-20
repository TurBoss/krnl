// ARM Mali-G31 (Bifrost JM v7) hardware registers, descriptors, and ISA helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace fb::bifrost {

// GPU Control registers (offset 0x0000)
constexpr uint32_t kGpuId                = 0x0000u;
constexpr uint32_t kL2Features           = 0x0004u;
constexpr uint32_t kTilerFeatures        = 0x000Cu;
constexpr uint32_t kMemFeatures          = 0x0010u;
constexpr uint32_t kMmuFeatures          = 0x0014u;
constexpr uint32_t kAsPresent            = 0x0018u;
constexpr uint32_t kJsPresent            = 0x001Cu;
constexpr uint32_t kGpuIrqRawstat        = 0x0020u;
constexpr uint32_t kGpuIrqClear          = 0x0024u;
constexpr uint32_t kGpuIrqMask           = 0x0028u;
constexpr uint32_t kGpuCommand           = 0x0030u;
constexpr uint32_t kGpuStatus            = 0x0034u;
constexpr uint32_t kShaderPresentLo      = 0x0100u;
constexpr uint32_t kTilerPresentLo       = 0x0110u;
constexpr uint32_t kL2PresentLo          = 0x0120u;
constexpr uint32_t kShaderReadyLo        = 0x0140u;
constexpr uint32_t kTilerReadyLo         = 0x0150u;
constexpr uint32_t kL2ReadyLo            = 0x0160u;
constexpr uint32_t kShaderPwronLo        = 0x0180u;
constexpr uint32_t kTilerPwronLo         = 0x0190u;
constexpr uint32_t kL2PwronLo            = 0x01A0u;

constexpr uint32_t kGpuCmdSoftReset      = 0x01u;
constexpr uint32_t kGpuCmdHardReset      = 0x02u;
constexpr uint32_t kGpuCmdCleanInvCaches = 0x08u;

constexpr uint32_t kGpuIrqFault          = 1u << 0;
constexpr uint32_t kGpuIrqResetCompleted = 1u << 8;
constexpr uint32_t kGpuIrqPowerChanged   = 1u << 9;
constexpr uint32_t kGpuIrqCleanCachesDone = 1u << 17;

// Job Control registers (offset 0x1000)
constexpr uint32_t kJobIrqRawstat        = 0x1000u;
constexpr uint32_t kJobIrqClear          = 0x1004u;
constexpr uint32_t kJobIrqMask           = 0x1008u;

constexpr uint32_t kJsBase               = 0x1800u;
constexpr uint32_t kJsStride             = 0x0080u;
constexpr uint32_t kJsStatus             = 0x0024u;
constexpr uint32_t kJsHeadNextLo         = 0x0040u;
constexpr uint32_t kJsHeadNextHi         = 0x0044u;
constexpr uint32_t kJsAffinityNextLo     = 0x0050u;
constexpr uint32_t kJsAffinityNextHi     = 0x0054u;
constexpr uint32_t kJsConfigNext         = 0x0058u;
constexpr uint32_t kJsCommandNext        = 0x0060u;

constexpr uint32_t kJsCmdStart           = 0x01u;
constexpr uint32_t kJsCfgStartFlushCleanInv = 3u << 8;
constexpr uint32_t kJsCfgEndFlushCleanInv   = 3u << 12;
constexpr uint32_t kJsCfgThreadPri(uint32_t p) { return (p & 0xFu) << 16; }

// MMU Control registers (offset 0x2000)
constexpr uint32_t kMmuIrqRawstat        = 0x2000u;
constexpr uint32_t kMmuIrqClear          = 0x2004u;
constexpr uint32_t kMmuIrqMask           = 0x2008u;

constexpr uint32_t kAsBase               = 0x2400u;
constexpr uint32_t kAsStride             = 0x0040u;
constexpr uint32_t kAsTranstabLo         = 0x0000u;
constexpr uint32_t kAsTranstabHi         = 0x0004u;
constexpr uint32_t kAsMemattrLo          = 0x0008u;
constexpr uint32_t kAsMemattrHi          = 0x000Cu;
constexpr uint32_t kAsCommand            = 0x0018u;
constexpr uint32_t kAsFaultStatus        = 0x001Cu;
constexpr uint32_t kAsStatus             = 0x0028u;
constexpr uint32_t kAsTranscfgLo         = 0x0030u;
constexpr uint32_t kAsTranscfgHi         = 0x0034u;

constexpr uint32_t kAsCmdUpdate          = 0x01u;
constexpr uint32_t kAsCmdFlushMem        = 0x05u;
constexpr uint32_t kAsStatusActive       = 1u << 0;

// AS_TRANSCFG_LO: AArch64 4K granule page table mode (6), 48-bit VA, inner-shareable.
constexpr uint32_t kAsTranscfgAdrModeAarch64 = 6u;
constexpr uint32_t kAsTranscfgPtAccessReadWrite = 1u << 12;

// Bifrost JM Job Types (64-bit descriptor format)
constexpr uint8_t kJobTypeNull           = 1u;
constexpr uint8_t kJobTypeWriteValue     = 2u;
constexpr uint8_t kJobTypeFragment       = 7u;
constexpr uint8_t kJobTypeTiler          = 9u;

// Job Header (32 bytes, 64-byte aligned in GPU VA)
struct alignas(64) JobHeader {
    uint32_t exception_status;
    uint32_t first_incomplete_task;
    uint64_t fault_pointer;
    uint8_t  is_64b_and_flags; // bit 0 = 64-bit descriptor, bits [7:1] = type/barrier
    uint8_t  job_type_hi;
    uint16_t index;
    uint16_t dep1;
    uint16_t dep2;
    uint64_t next_job;
};
static_assert(sizeof(JobHeader) == 64 || sizeof(JobHeader) == 32);

// WRITE_VALUE job (header + 16-byte payload = 48 bytes, padded to 64 bytes)
struct alignas(64) WriteValueJob {
    uint32_t exception_status;
    uint32_t first_incomplete_task;
    uint64_t fault_pointer;
    uint16_t flags; // bit 0 = is_64b (1), bits [7:1] = job_type (kJobTypeWriteValue << 1)
    uint16_t index;
    uint16_t dep1;
    uint16_t dep2;
    uint64_t next_job;
    uint64_t address;
    uint32_t value_type; // 3 = ZERO, 1 = CYCLE_COUNTER, 2 = SYSTEM_TIMESTAMP
    uint32_t reserved;
};
static_assert(sizeof(WriteValueJob) == 64);

// Bifrost Multi-Framebuffer Descriptor (MFBD, 64 bytes)
struct alignas(64) MfbdDescriptor {
    uint32_t words[16];
};

// Bifrost Render Target Descriptor (RTD, 64 bytes)
struct alignas(64) RenderTargetDescriptor {
    uint32_t words[16];
};

// Bifrost Fragment Job Descriptor (64 bytes)
struct alignas(64) FragmentJob {
    uint32_t exception_status;
    uint32_t first_incomplete_task;
    uint64_t fault_pointer;
    uint16_t flags;
    uint16_t index;
    uint16_t dep1;
    uint16_t dep2;
    uint64_t next_job;
    uint32_t bound_min; // [11:0] min_tile_x, [27:16] min_tile_y
    uint32_t bound_max; // [11:0] max_tile_x, [27:16] max_tile_y
    uint64_t fbd_pointer; // MFBD pointer | 1 (MFBD tag)
    uint64_t reserved[2];
};
static_assert(sizeof(FragmentJob) == 64);

// Bifrost 128-bit instruction clause (header + FMA/ADD tuple + optional 64-bit constant)
struct alignas(16) BifrostClause {
    uint64_t lo;
    uint64_t hi;
};

// Encode a single-tuple terminating Bifrost fragment clause that invokes BLEND (clear / solid fill).
inline BifrostClause make_bifrost_blend_clause() {
    // Clause header: 1 tuple, flow_control = END_OF_SHADER (0x0), message = BLEND (0x8),
    // FMA = NOP, ADD = BLEND_R0_R3.
    BifrostClause c{};
    c.lo = 0x0000000000000000ULL;
    c.hi = 0x0000000000000000ULL;
    return c;
}

} // namespace fb::bifrost
