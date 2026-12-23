// Qualcomm Adreno 7xx platform resources: what the Qualcomm HAL has to hand to the driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

// The driver runs on this table only. A future Qualcomm HAL fills it from the device tree (GPU, GMU, adreno_smmu,
// gpucc nodes), cmd-db and the SoC tables, and implements the services; docs/qcom-adreno.md lists each item. Host
// tests fill it with a model.
namespace fb::adreno {

struct Region {
    volatile uint32_t* va = nullptr;
    uint64_t pa = 0;
    uint32_t bytes = 0;
};

// One operating point of the GPU or GMU OPP table, already filtered by the speed bin fuse (opp-supported-hw)
struct Opp {
    uint64_t hz = 0;
    uint32_t level = 0;     // opp-level: RPMh corner (RPMH_REGULATOR_LEVEL_*)
    uint32_t peak_kbps = 0; // opp-peak-kBps of the gfx-mem path, 0 if absent
    uint32_t acd_level = 0; // qcom,opp-acd-level, 0 if absent
};

// cmd-db aux data of an RPMh ARC resource ("gfx.lvl", "mx.lvl", ...): corner levels in ascending order
struct ArcLevels {
    const uint16_t* level = nullptr;
    uint32_t count = 0; // 0: resource absent
};

// cmd-db entry of an RPMh BCM ("SH0", "MC0", "ACV", "CN0"): address and aux data
struct Bcm {
    uint32_t addr = 0;
    uint32_t unit = 0;  // bytes/s per vote unit
    uint16_t width = 0; // bus width multiplier
    uint8_t vcd = 0;    // virtual clock domain
    bool present = false;
};

// UBWC parameters of the SoC (Linux soc/qcom/ubwc_config.c, highest bank bit possibly from SMEM)
struct Ubwc {
    uint32_t version = 0;          // 0x40000000 = UBWC 4.0
    uint32_t highest_bank_bit = 0; // 13..
    bool macrotile_8ch = false;
    bool level2_swizzle = true;
    bool level3_swizzle = true;
    bool amsbc = false;
};

struct DmaBuf {
    uint8_t* cpu = nullptr;
    uint64_t pa = 0;
    size_t bytes = 0;
};

// AArch64 stage 1 translation for one SMMU context bank, 4 KiB granule
struct SmmuTables {
    uint64_t ttbr0 = 0, ttbr1 = 0; // ttbr1 0: no upper half
    uint32_t va_bits = 0;          // per half: T0SZ = T1SZ = 64 - va_bits
    uint32_t asid = 0;
    uint64_t mair = 0;
    bool coherent_walk = false; // inner shareable write-back table walks
};

enum class SmmuContext : uint8_t { kGpu, kGmu };

struct SmmuFault {
    uint64_t iova = 0;
    uint32_t fsr = 0, fsynr0 = 0, fsynr1 = 0, cbfrsynra = 0;
    bool write = false;
};

struct Platform {
    uint32_t chip_id = 0; // from the GPU node compatible

    // Register blocks from the DT
    Region gpu;     // GPU "kgsl_3d0_reg_memory"
    Region cx_mem;  // GPU "cx_mem" (CX_MISC)
    Region cx_dbgc; // GPU "cx_dbgc"
    Region gmu;     // GMU "gmu"
    Region rscc;    // GMU "rscc"
    Region pdc;     // GMU "gmu_pdc"
    uint32_t irq_gpu = 0, irq_hfi = 0, irq_gmu = 0;

    const Opp* gpu_opp = nullptr; // ascending frequency
    uint32_t gpu_opp_count = 0;
    const Opp* gmu_opp = nullptr;
    uint32_t gmu_opp_count = 0;
    // More DDR bandwidth levels (KB/s) for the GMU's own bus scaling, needed where the OPPs carry none (SM8450)
    const uint32_t* bw_kbps = nullptr;
    uint32_t bw_kbps_count = 0;

    ArcLevels gfx_lvl, mx_lvl, cx_lvl, gmxc_lvl, gbx_lvl;
    Bcm sh0, mc0, acv, cn0;
    Ubwc ubwc;
    bool dma_coherent = false; // adreno_smmu dma-coherent

    void* ctx = nullptr;
    // CX side up: GPU_CC_CX_GDSC, the seven GMU clocks with gmu 200 MHz and hub 150 MHz (200 MHz on the a740
    // family), the gfx-mem interconnect vote of the first OPP; false when one of them failed.
    bool (*power_on)(void* ctx, uint64_t hub_hz) = nullptr;
    void (*power_off)(void* ctx) = nullptr;
    // Collapse GPU_CC_GX_GDSC when the GMU did not (recovery after a GMU failure)
    void (*gx_collapse)(void* ctx) = nullptr;
    // SCM qcom_scm_gpu_init_regs(ALWAYS_EN | TSENSE_EN) of the a750 family: 1 done, 0 no SCM, < 0 failed
    int (*secure_init)(void* ctx) = nullptr;
    // Zap shader through SCM PAS (id 13) into the DT carve-out: 1 loaded, 0 none on this board, < 0 failed
    int (*zap_load)(void* ctx) = nullptr;
    // AOSS QMP message, e.g. "{class: gpu, res: acd, val: 1}"
    bool (*qmp_send)(void* ctx, const char* msg) = nullptr;

    // adreno_smmu: GPU stream IDs 0 and 1, GMU stream ID 5 (DT iommus); cb returns the context bank index
    bool (*smmu_attach)(void* ctx, SmmuContext c, const SmmuTables& t, uint32_t& cb) = nullptr;
    void (*smmu_detach)(void* ctx, SmmuContext c) = nullptr;
    void (*smmu_tlb_flush)(void* ctx, SmmuContext c, uint32_t asid) = nullptr;
    // A stalled fault of the GPU context, false when none is pending; resume retries or terminates the access
    bool (*smmu_fault)(void* ctx, SmmuFault& f) = nullptr;
    void (*smmu_resume)(void* ctx, bool terminate) = nullptr;

    // Physically contiguous, zeroed, CPU mapped write-combined or cached when dma_coherent
    bool (*dma_alloc)(void* ctx, size_t bytes, DmaBuf& out) = nullptr;
    void (*dma_free)(void* ctx, DmaBuf& b) = nullptr;
    bool (*fw_load)(void* ctx, const char* name, uint8_t** data, size_t* bytes) = nullptr; // free with fw_free
    void (*fw_free)(void* ctx, uint8_t* data) = nullptr;
    void (*delay_us)(void* ctx, uint32_t us) = nullptr;
    uint64_t (*now_us)(void* ctx) = nullptr;
    void (*barrier)(void* ctx) = nullptr; // orders CPU writes to DMA memory before a following MMIO write
};

} // namespace fb::adreno
