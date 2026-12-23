// ARM Mali-G31 (Bifrost JM v7) hardware registers, descriptors, and ISA helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "drivers/mali-common/regs.h"

namespace fb::bifrost {

using namespace mali_common;

// GPU_COMMAND of the job manager generation
constexpr uint32_t kJsPresent            = 0x001Cu;
constexpr uint32_t kGpuCmdSoftReset      = 0x01u;
constexpr uint32_t kGpuCmdHardReset      = 0x02u;
constexpr uint32_t kGpuCmdCleanInvCaches = 0x08u;

// Job slots (offset 0x1800)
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

// AS_TRANSCFG_LO bit 12 as set since bring-up; unverified, it lies in INA_BITS (bits 13:6, panthor_mmu_regs.h)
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
