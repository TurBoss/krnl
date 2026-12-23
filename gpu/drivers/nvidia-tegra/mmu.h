// NVIDIA Tegra20 GART / Tegra30 SMMU: the device address space of host1x, gr2d, gr3d and the display
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nvidia-tegra/soc.h"
#include "core/vec.h"

namespace fb::tegra {

constexpr uint32_t kPage = 4096u;

// A 4 KiB page that the SMMU reads (its tables), mapped write-combining for the CPU
struct TablePage {
    uint64_t bus = 0;
    uint32_t* cpu = nullptr;
};
struct TableAlloc {
    void* ctx = nullptr;
    bool (*alloc)(void* ctx, TablePage& out) = nullptr;
};

class Iommu {
public:
    // Tegra30: SMMU with one address space (ASID 0) for all GPU and display clients; Tegra20: GART aperture
    bool init(const Soc& s, const TableAlloc& tables);
    uint32_t base() const { return base_; }
    uint64_t size() const { return size_; }
    // count pages at bus[i] from iova on, iova inside [base, base + size)
    bool map(uint32_t iova, const uint64_t* bus, uint32_t count);
    bool map_linear(uint32_t iova, uint64_t bus, uint32_t bytes);
    void unmap(uint32_t iova, uint32_t bytes);
    // The bus address a client reads at iova (from the tables, as the hardware walks them)
    bool translate(uint32_t iova, uint64_t& bus) const;

private:
    template <class At> bool map_at(uint32_t iova, uint32_t count, const At& at);
    bool set(uint32_t iova, uint32_t entry);
    void flush();

    Soc soc_;
    TableAlloc tables_;
    TablePage pd_;
    gpu::Vec<TablePage> pts_; // per PDE, bus 0 where absent
    uint32_t base_ = 0;
    uint64_t size_ = 0;
    gpu::Vec<uint32_t> gart_; // Tegra20: the entries written, as the GART cannot be read back by index
};

namespace smmu {
// MC registers of the Tegra30 SMMU (Linux drivers/iommu/tegra-smmu.c:86-160)
constexpr uint32_t kConfig = 0x010, kTlbConfig = 0x014, kPtcConfig = 0x018, kPtbAsid = 0x01c, kPtbData = 0x020;
constexpr uint32_t kTlbFlush = 0x030, kPtcFlush = 0x034;
constexpr uint32_t kRead = 1u << 31, kWrite = 1u << 30, kNonsecure = 1u << 29, kNext = 1u << 28;
constexpr uint32_t kAsidEnable = 1u << 31;
constexpr uint32_t kTlbHitUnderMiss = 1u << 29, kTlbLines = 16; // tegra30.c:1185 num_tlb_lines
constexpr uint32_t kPtcEnable = 1u << 29, kPtcIndexMap = 0x3f;
constexpr uint32_t kTlbFlushAll = 0, kPtcFlushAll = 0;
// ASID registers of the swgroups DC, DCB, G2 (gr2d), NV, NV2 (gr3d units), HC (host1x) (tegra30.c:1142-1157)
constexpr uint32_t kSwgroupAsid[] = {0x240, 0x244, 0x24c, 0x268, 0x26c, 0x250};
// Client translation enables of these swgroups (tegra30.c:36-1140 regs.smmu of display*, g2*, fdc*, idx*, tex*, host1x*)
constexpr uint32_t kClientReg0 = 0x228, kClientMask0 = 0x03DF0DFEu;
constexpr uint32_t kClientReg1 = 0x22c, kClientMask1 = 0x00590003u;
} // namespace smmu

namespace gart {
// UNVERIFIED: from the removed Linux drivers/iommu/tegra-gart.c (not in the local tree); aperture from tegra20.dtsi:769
constexpr uint32_t kConfig = 0x24, kEntryAddr = 0x28, kEntryData = 0x2c, kValid = 1u << 31;
constexpr uint32_t kBase = 0x58000000u, kSize = 32u << 20;
} // namespace gart

} // namespace fb::tegra
