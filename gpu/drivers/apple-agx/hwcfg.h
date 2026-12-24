// Apple AGX per-chip firmware configuration: MMIO windows of the firmware and buffer sizes of commands
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Values from Asahi Linux drm/asahi hw/t8103.rs, t8112.rs, t600x.rs and t602x.rs (documentation only, cited per entry).

#pragma once

#include <stdint.h>

#include "drivers/apple-agx/regs.h"

namespace fb::apple_agx::hw {

// One firmware MMIO window: HwDataB.io_mappings[index] (gpu.rs:945-1005)
struct IoMap {
    uint8_t index;
    uint64_t base;
    uint32_t size, count, stride;
    bool per_die, rw;
};

// hw/t8103.rs:68-88
inline constexpr IoMap kT8103[] = {
    {0, 0x204d00000, 0x1c000, 1, 0, false, true},  {1, 0x20e100000, 0x4000, 1, 0, false, false},
    {2, 0x23b104000, 0x4000, 1, 0, false, true},   {3, 0x204000000, 0x20000, 1, 0, false, true},
    {7, 0x23b2e8000, 0x1000, 1, 0, false, false},  {8, 0x23bc00000, 0x1000, 1, 0, false, true},
    {9, 0x204d80000, 0x5000, 1, 0, false, true},   {10, 0x204d61000, 0x1000, 1, 0, false, true},
    {11, 0x200000000, 0xd6400, 1, 0, false, true}, {13, 0x23b738000, 0x1000, 1, 0, false, true},
};
// hw/t8112.rs:81-101
inline constexpr IoMap kT8112[] = {
    {0, 0x204d00000, 0x14000, 1, 0, false, true},  {1, 0x20e100000, 0x4000, 1, 0, false, false},
    {2, 0x23b0c4000, 0x4000, 1, 0, false, true},   {3, 0x204000000, 0x20000, 1, 0, false, true},
    {7, 0x23b2c0000, 0x1000, 1, 0, false, false},  {9, 0x204d80000, 0x8000, 1, 0, false, true},
    {10, 0x204d61000, 0x1000, 1, 0, false, true},  {11, 0x200000000, 0xd6400, 1, 0, false, true},
    {16, 0x204e00000, 0x10000, 1, 0, false, true}, {17, 0x27d050000, 0x4000, 1, 0, false, true},
    {18, 0x23b3d0000, 0x1000, 1, 0, false, true},  {19, 0x23b3c0000, 0x1000, 1, 0, false, false},
};
// hw/t600x.rs:9-44: iomaps(mcc, has_die1); MCache count is the MCC count
#define AGX_T600X_IOMAPS(MCC)                                                                                    \
    {0, 0x404d00000, 0x1c000, 1, 0, false, true}, {1, 0x20e100000, 0x4000, 1, 0, false, false},                  \
        {2, 0x28e104000, 0x4000, 1, 0, false, true}, {3, 0x404000000, 0x20000, 1, 0, false, true},               \
        {7, 0x28e494000, 0x4000, 1, 0, true, false}, {9, 0x404d80000, 0x8000, 1, 0, false, true},                \
        {10, 0x204d61000, 0x1000, 1, 0, false, true}, {11, 0x200000000, 0xd8000, MCC, 0x1000000, true, true},    \
        {14, 0x2643c4000, 0x1000, 1, 0, false, true}, {18, 0x28e3d0000, 0x1000, 1, 0, false, true},              \
        {19, 0x28e3c0000, 0x2000, 1, 0, false, false}
inline constexpr IoMap kT6000[] = {AGX_T600X_IOMAPS(4)};
inline constexpr IoMap kT6001[] = {AGX_T600X_IOMAPS(8)};
inline constexpr IoMap kT6002[] = {AGX_T600X_IOMAPS(8), {15, 0x22643c4000, 0x1000, 1, 0, false, true}};
#undef AGX_T600X_IOMAPS
// hw/t602x.rs:9-46: iomaps(chip, mcc); AnalogTemp differs on t6020
#define AGX_T602X_IOMAPS(MCC, TEMP)                                                                              \
    {0, 0x404d00000, 0x144000, 1, 0, false, true}, {1, 0x20e100000, 0x4000, 1, 0, false, false},                 \
        {2, 0x28e106000, 0x4000, 1, 0, false, true}, {3, 0x404000000, 0x20000, 1, 0, false, true},               \
        {7, TEMP, 0x4000, 1, 0, true, false}, {9, 0x404e08000, 0x8000, 1, 0, false, true},                       \
        {11, 0x200000000, 0xd8000, MCC, 0x1000000, true, true}, {12, 0x28e118000, 0x4000, 1, 0, false, false},   \
        {18, 0x28e3d0000, 0x4000, 1, 0, false, true}, {19, 0x28e3c0000, 0x4000, 1, 0, false, false},             \
        {20, 0x28e3d8000, 0x4000, 1, 0, false, true}, {21, 0x404eac000, 0x4000, 1, 0, true, true}
inline constexpr IoMap kT6020[] = {AGX_T602X_IOMAPS(4, 0x28e460000)};
inline constexpr IoMap kT6021[] = {AGX_T602X_IOMAPS(8, 0x28e478000)};
inline constexpr IoMap kT6022[] = {AGX_T602X_IOMAPS(8, 0x28e478000)};
#undef AGX_T602X_IOMAPS

struct ChipFw {
    uint16_t chip_id;
    const IoMap* iomaps;
    uint32_t niomaps;
    uint32_t preempt1, preempt2, preempt3; // render preemption buffers (buffer.rs:597-610)
    uint32_t compute_preempt1;             // compute preemption buffer (queue/compute.rs:80-89)
    uint32_t tiling_control;               // G13 and G14X (queue/render.rs:245-254)
    uint64_t sram_base, sram_size;         // G14X: HwDataB.sgx_sram_ptr window (gpu.rs:579-601)
};

template <uint32_t N> constexpr uint32_t count_of(const IoMap (&)[N]) { return N; }

// hw/t8103.rs:31, t8112.rs, t600x.rs:73, t602x.rs:76, 144-178
inline constexpr ChipFw kChipFw[] = {
    {0x8103, kT8103, count_of(kT8103), 0x540, 0x280, 0x20, 0x7f80, 0xa041, 0, 0},
    {0x8112, kT8112, count_of(kT8112), 0x540, 0x280, 0x20, 0x10000, 0xa041, 0, 0},
    {0x6000, kT6000, count_of(kT6000), 0x540, 0x280, 0x20, 0x3bd00, 0xa540, 0, 0},
    {0x6001, kT6001, count_of(kT6001), 0x540, 0x280, 0x20, 0x3bd00, 0xa540, 0, 0},
    {0x6002, kT6002, count_of(kT6002), 0x540, 0x280, 0x20, 0x3bd00, 0xa540, 0, 0},
    {0x6020, kT6020, count_of(kT6020), 0x540, 0x280, 0x40, 0x25980, 0x180340, 0x404d60000, 0x20000},
    {0x6021, kT6021, count_of(kT6021), 0x540, 0x280, 0x40, 0x25980, 0x180340, 0x404d60000, 0x20000},
    {0x6022, kT6022, count_of(kT6022), 0x540, 0x280, 0x40, 0x4b300, 0x180340, 0x404d60000, 0x20000},
};

inline const ChipFw* chip_fw(uint16_t chip_id) {
    for (const auto& c : kChipFw)
        if (c.chip_id == chip_id) return &c;
    return nullptr;
}

// Physical distance of the dies (gpu.rs:985)
constexpr uint64_t kDieStride = 0x2000000000ull;

} // namespace fb::apple_agx::hw
