// Qualcomm Adreno 7xx GPU and GMU address spaces: AArch64 stage 1 page tables for the adreno SMMU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"
#include "drivers/qcom-adreno/platform.h"

// Adreno a5xx+ uses the AArch64 long descriptor format with 4 KiB granule in the SMMU (adreno_pm4.xml
// CP_SMMU_TABLE_UPDATE, Linux msm_iommu.c / io-pgtable-arm). The GPU VA has 49 bits: bit 48 selects TTBR1 (global,
// privileged buffers of the driver) over TTBR0 (a process).
namespace fb::adreno::mmu {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kBlock2M = 2ull << 20;
constexpr uint32_t kVaBits = 48;
constexpr uint64_t kUpperHalf = 1ull << 48; // GPU address bit of TTBR1 mappings
constexpr uint64_t kVaMask = (1ull << kVaBits) - 1;

// MAIR attribute indices and the MAIR value of the tables (Linux io-pgtable-arm ARM_LPAE_MAIR_ATTR_*)
enum Attr : uint32_t { kAttrNonCached = 0, kAttrCached = 1, kAttrDevice = 2, kAttrInnerNcOuterWb = 3 };
constexpr uint64_t kMair = 0x44ull | (0xffull << 8) | (0x04ull << 16) | (0xf4ull << 24);

enum Flag : uint32_t {
    kRead = 1u << 0,
    kWrite = 1u << 1,
    kPriv = 1u << 2,   // only privileged (APRIV) GPU accesses
    kCached = 1u << 3, // inner/outer write-back, for buffers with coherent CPU access
    kNoExec = 1u << 4,
    kGlobal = 1u << 5, // not tagged with the ASID
};

// Descriptor bits (ARMv8 VMSA stage 1)
constexpr uint64_t kDescValid = 1ull << 0;
constexpr uint64_t kDescTable = 1ull << 1; // also "page" at level 3
constexpr uint64_t kDescApUnpriv = 1ull << 6;
constexpr uint64_t kDescApReadOnly = 1ull << 7;
constexpr uint64_t kDescShInner = 3ull << 8;
constexpr uint64_t kDescShOuter = 2ull << 8;
constexpr uint64_t kDescAf = 1ull << 10;
constexpr uint64_t kDescNg = 1ull << 11;
constexpr uint64_t kDescPxn = 1ull << 53;
constexpr uint64_t kDescXn = 1ull << 54;
constexpr uint64_t kDescAddr = 0x0000fffffffff000ull;

uint64_t leaf_bits(uint32_t flags, bool coherent);

class PageTable {
public:
    PageTable() = default;
    PageTable(const PageTable&) = delete;
    PageTable& operator=(const PageTable&) = delete;
    ~PageTable() { destroy(); }

    // 48 bit VAs walk four levels, 39 bit VAs three
    bool init(const Platform& p, uint32_t va_bits = kVaBits);
    void destroy();
    // va and pa page aligned; uses 2 MiB blocks where both line up. False without memory or when a page is mapped
    // already (nothing of the request stays mapped then).
    bool map(uint64_t va, uint64_t pa, uint64_t bytes, uint32_t flags);
    void unmap(uint64_t va, uint64_t bytes);
    // PA of va, or ~0 when not mapped; desc returns the leaf descriptor
    uint64_t translate(uint64_t va, uint64_t* desc = nullptr) const;
    uint64_t root_pa() const { return root_pa_; }
    uint32_t va_bits() const { return va_bits_; }
    size_t table_pages() const { return tables_.size(); }

private:
    uint64_t* table_cpu(uint64_t pa) const;
    uint64_t new_table();
    uint64_t* leaf_slot(uint64_t va, uint32_t leaf_level, bool alloc);
    uint32_t top_level() const { return va_bits_ > 39 ? 0 : 1; }
    static uint32_t index(uint64_t va, uint32_t level) {
        return static_cast<uint32_t>((va >> (39 - 9 * level)) & 511u);
    }

    const Platform* p_ = nullptr;
    uint32_t va_bits_ = kVaBits;
    uint64_t root_pa_ = 0;
    usr::Vec<DmaBuf> tables_; // sorted by pa
};

} // namespace fb::adreno::mmu
