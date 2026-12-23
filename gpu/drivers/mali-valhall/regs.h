// Arm Mali Valhall CSF registers that the job manager generation does not have: GPU commands, MCU, doorbells
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/mali-common/regs.h"

namespace fb::valhall {

using namespace mali_common;

// Register offsets and fields after panthor_gpu_regs.h and panthor_fw_regs.h
constexpr uint32_t kGpuCsfId             = 0x001Cu;
constexpr uint32_t kGpuL2Config          = 0x0048u;
constexpr uint32_t kGpuFeaturesLo        = 0x0060u;
constexpr uint32_t kGpuTimestampLo       = 0x0098u;
constexpr uint32_t kGpuThreadMaxThreads  = 0x00A0u;
constexpr uint32_t kGpuThreadMaxWorkgroup = 0x00A4u;
constexpr uint32_t kGpuThreadFeatures    = 0x00ACu;
constexpr uint32_t kGpuTextureFeatures0  = 0x00B0u;
constexpr uint32_t kGpuCoherencyFeatures = 0x0300u;
constexpr uint32_t kGpuCoherencyProtocol = 0x0304u;
constexpr uint32_t kCoherencyAceLite = 0u, kCoherencyAce = 1u, kCoherencyNone = 31u;

constexpr uint32_t kGpuIrqProtmFault       = 1u << 1;
constexpr uint32_t kGpuIrqMcuStatusChanged = 1u << 19;

// GPU_COMMAND: type in bits 7:0, payload above
constexpr uint32_t gpu_cmd(uint32_t type, uint32_t payload) { return type | payload << 8; }
constexpr uint32_t kGpuCmdSoftReset = gpu_cmd(1, 1);
constexpr uint32_t kGpuCmdHardReset = gpu_cmd(1, 2);
constexpr uint32_t kCacheClean = 1u, kCacheInvalidate = 2u;
constexpr uint32_t gpu_cmd_flush_caches(uint32_t l2, uint32_t lsc, uint32_t other) {
    return gpu_cmd(4, l2 | lsc << 4 | other << 8);
}

// MCU (0x0700)
constexpr uint32_t kMcuControl = 0x0700u;
constexpr uint32_t kMcuStatus  = 0x0704u;
constexpr uint32_t kMcuControlDisable = 0u, kMcuControlEnable = 1u, kMcuControlAuto = 2u;
constexpr uint32_t kMcuStatusDisabled = 0u, kMcuStatusEnabled = 1u, kMcuStatusHalt = 2u, kMcuStatusFatal = 3u;

// JOB_IRQ bits: one per CSG slot, bit 31 for the global interface
constexpr uint32_t kJobIrqGlobal = 1u << 31;

constexpr uint32_t kLatestFlushId = 0x10000u;
constexpr uint32_t doorbell(uint32_t i) { return 0x80000u + i * 0x10000u; }
constexpr uint32_t kGlobalDoorbell = 0;

// The register window of the RK3588 device tree (reg = <0xfb000000 0x200000>) holds 24 doorbell pages.
constexpr uint32_t doorbells_in(uint32_t mmio_bytes) { return mmio_bytes > 0x80000u ? (mmio_bytes - 0x80000u) / 0x10000u : 0u; }

} // namespace fb::valhall
