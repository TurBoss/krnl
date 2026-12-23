// NVIDIA Tegra20 GART / Tegra30 SMMU address space
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nvidia-tegra/mmu.h"
#include "abi/endian.h"

namespace fb::tegra {

namespace {

constexpr uint32_t kPdeCount = 1024u, kPteCount = 1024u;
constexpr uint32_t kAttr = smmu::kRead | smmu::kWrite | smmu::kNonsecure;
constexpr uint64_t kBus32 = uint64_t{1} << 32;

uint32_t frame(uint64_t bus) { return static_cast<uint32_t>(bus >> 12); }

} // namespace

bool Iommu::init(const Soc& s, const TableAlloc& tables) {
    soc_ = s, tables_ = tables;
    if (!s.mc) return false;
    if (!s.t30()) {
        base_ = gart::kBase, size_ = gart::kSize;
        if (!gart_.resize(gart::kSize / kPage)) return false;
        for (uint32_t i = 0; i < gart_.size(); ++i) {
            gart_[i] = 0;
            wr(s.mc + gart::kEntryAddr, gart::kBase + i * kPage);
            wr(s.mc + gart::kEntryData, 0);
        }
        wr(s.mc + gart::kConfig, 1);
        return true;
    }
    // The whole 32-bit space but its first and last 1 MiB
    base_ = 1u << 20, size_ = kBus32 - 2u * (1u << 20);
    if (!tables_.alloc || !tables_.alloc(tables_.ctx, pd_) || pd_.bus >= kBus32 || !pts_.resize(kPdeCount)) return false;
    for (uint32_t i = 0; i < kPdeCount; ++i) pd_.cpu[i] = 0, pts_[i] = {};
    const uintptr_t mc = s.mc;
    wr(mc + smmu::kPtcConfig, smmu::kPtcEnable | smmu::kPtcIndexMap);
    wr(mc + smmu::kTlbConfig, smmu::kTlbHitUnderMiss | smmu::kTlbLines);
    wr(mc + smmu::kPtcFlush, smmu::kPtcFlushAll);
    wr(mc + smmu::kTlbFlush, smmu::kTlbFlushAll);
    wr(mc + smmu::kPtbAsid, 0);
    wr(mc + smmu::kPtbData, frame(pd_.bus) | kAttr);
    (void)rd(mc + smmu::kPtbAsid);
    for (uint32_t reg : smmu::kSwgroupAsid) wr(mc + reg, smmu::kAsidEnable);
    wr(mc + smmu::kClientReg0, rd(mc + smmu::kClientReg0) | smmu::kClientMask0);
    wr(mc + smmu::kClientReg1, rd(mc + smmu::kClientReg1) | smmu::kClientMask1);
    wr(mc + smmu::kConfig, 1);
    return true;
}

bool Iommu::set(uint32_t iova, uint32_t entry) {
    if (!soc_.t30()) {
        const uint32_t i = (iova - base_) / kPage;
        gart_[i] = entry;
        wr(soc_.mc + gart::kEntryAddr, iova & ~(kPage - 1));
        wr(soc_.mc + gart::kEntryData, entry);
        return true;
    }
    const uint32_t pde = iova >> 22;
    TablePage& pt = pts_[pde];
    if (!pt.cpu) {
        if (!entry) return true;
        if (!tables_.alloc(tables_.ctx, pt) || pt.bus >= kBus32) return pt = {}, false;
        for (uint32_t i = 0; i < kPteCount; ++i) pt.cpu[i] = 0;
        pd_.cpu[pde] = abi::cpu_to_le32(frame(pt.bus) | kAttr | smmu::kNext);
    }
    pt.cpu[(iova >> 12) & (kPteCount - 1)] = abi::cpu_to_le32(entry);
    return true;
}

void Iommu::flush() {
    if (!soc_.t30()) {
        (void)rd(soc_.mc + gart::kConfig);
        return;
    }
    wr(soc_.mc + smmu::kPtcFlush, smmu::kPtcFlushAll);
    wr(soc_.mc + smmu::kTlbFlush, smmu::kTlbFlushAll);
    (void)rd(soc_.mc + smmu::kPtbAsid);
}

template <class At> bool Iommu::map_at(uint32_t iova, uint32_t count, const At& at) {
    if (iova % kPage || iova < base_ || uint64_t{iova} + uint64_t{count} * kPage > base_ + size_) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t bus = at(i);
        const uint32_t e = soc_.t30() ? frame(bus) | kAttr : static_cast<uint32_t>(bus) | gart::kValid;
        const uint64_t limit = soc_.t30() ? kBus32 : gart::kValid;
        if (bus % kPage || bus >= limit || !set(iova + i * kPage, e)) {
            unmap(iova, i * kPage);
            return false;
        }
    }
    flush();
    return true;
}

bool Iommu::map(uint32_t iova, const uint64_t* bus, uint32_t count) {
    return map_at(iova, count, [&](uint32_t i) { return bus[i]; });
}

bool Iommu::map_linear(uint32_t iova, uint64_t bus, uint32_t bytes) {
    return bytes % kPage == 0 && map_at(iova, bytes / kPage, [&](uint32_t i) { return bus + uint64_t{i} * kPage; });
}

void Iommu::unmap(uint32_t iova, uint32_t bytes) {
    for (uint32_t off = 0; off < bytes; off += kPage) {
        const uint32_t va = iova + off;
        if (va >= base_ && va - base_ < size_) (void)set(va, 0);
    }
    flush();
}

bool Iommu::translate(uint32_t iova, uint64_t& bus) const {
    if (iova < base_ || iova - base_ >= size_) return false;
    uint32_t e = 0;
    if (!soc_.t30()) {
        e = gart_[(iova - base_) / kPage];
        if (!(e & gart::kValid)) return false;
        bus = (e & ~gart::kValid & ~(kPage - 1)) | (iova & (kPage - 1));
        return true;
    }
    const uint32_t pde = abi::le32_to_cpu(pd_.cpu[iova >> 22]);
    if (!(pde & smmu::kNext)) return false;
    const TablePage& pt = pts_[iova >> 22];
    if (!pt.cpu || frame(pt.bus) != (pde & 0x3FFFFFu)) return false;
    e = abi::le32_to_cpu(pt.cpu[(iova >> 12) & (kPteCount - 1)]);
    if (!(e & smmu::kRead)) return false;
    bus = uint64_t{e & 0x3FFFFFu} << 12 | (iova & (kPage - 1));
    return true;
}

} // namespace fb::tegra
