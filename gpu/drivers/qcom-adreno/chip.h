// Qualcomm Adreno 7xx chip identification: chip IDs, families, firmware names and per-chip parameters
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace fb::adreno {

// Linux drm/msm ADRENO_7XX_GEN1..3; X1-85 (gen70500) is a gen2 part like a740.
enum class Family : uint8_t { kGen1, kGen2, kGen3 };

struct ChipInfo {
    uint32_t chip_id;     // as in the DT compatible "qcom,adreno-<chip_id>" or derived from "qcom,adreno-730.1"
    const char* name;
    Family family;
    const char* sqe_fw;   // relative to the firmware directories
    const char* gmu_fw;
    uint32_t gmem_bytes;
    uint32_t gmu_chip_id; // 0: derived from chip_id
    uint32_t gmu_cgc_mode;
    bool ifpc;            // the GMU may collapse GX between frames
    bool secure_init;     // needs the SCM GPU init call (or a writable fuse register) before the GMU boots
    uint32_t acv_perfmode;      // ACV BCM perf mode bit the GMU votes above acv_perfmode_kbps
    uint32_t acv_perfmode_kbps;
    uint32_t num_ccu;           // colour/depth cache units, each with its share of GMEM in sysmem rendering
};

// Bus widths of the bandwidth BCMs the GMU votes on (a7xx_catalog.c .bcms: SH0 16, MC0 4, ACV fixed)
constexpr uint32_t kSh0BusWidth = 16, kMc0BusWidth = 4;

// Chip ID from the first DT compatible string; false for strings that do not name an Adreno.
bool parse_compatible(const char* compat, size_t len, uint32_t& chip_id);
const ChipInfo* find_chip(uint32_t chip_id);
// The GMU takes the chip ID with minor and patch level packed into four bits each.
uint32_t gmu_chip_id(const ChipInfo& c);

inline bool a740_family(const ChipInfo& c) { return c.family != Family::kGen1; }
inline bool a750_family(const ChipInfo& c) { return c.family == Family::kGen3; }
// Compute const file in vec4: doubled on a7xx, "although this doesn't work on X1-85" (Mesa ir3_compiler.c, which
// still uses 512 there); 256 on X1-85 until hardware shows otherwise
inline uint32_t cs_max_const_vec4(const ChipInfo& c) { return c.chip_id == 0x43050c01 ? 256 : 512; }

} // namespace fb::adreno
