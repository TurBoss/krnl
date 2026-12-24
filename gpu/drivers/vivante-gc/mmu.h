// Vivante GC MMU page tables: version 1 (one flat table) and version 2 (master and slave TLBs)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "core/vec.h"
#include "drivers/vivante-gc/regs.h"

namespace fb::viv {

constexpr uint32_t kPage = 4096;

// A page of table memory: the CPU's view and the bus address the MMU reads
struct TablePage {
    uint32_t* cpu = nullptr;
    uint64_t bus = 0;
};

// Version 1, Linux etnaviv_iommu.c: one 32-bit bus address per 4 KiB page from kV1Base on. Unmapped entries point
// to the safe page, as the MMU has no valid bit. Below kV1Base the GPU reaches bus memory through the linear window.
class MmuV1 {
public:
    static constexpr uint64_t kV1Base = 0x80000000u;

    void init(uint32_t* entries, uint64_t bus, uint32_t count, uint64_t safe) {
        _t = entries, _bus = bus, _n = count, _safe = static_cast<uint32_t>(safe);
        for (uint32_t i = 0; i < _n; ++i) _t[i] = abi::cpu_to_le32(_safe);
    }
    uint64_t va_base() const { return kV1Base; }
    uint64_t va_limit() const { return kV1Base + uint64_t{_n} * kPage; }
    uint64_t table_bus() const { return _bus; }

    // Entries are 32 bits: pages above 4 GiB cannot be mapped
    bool map(uint64_t va, const uint64_t* bus, uint32_t count) {
        if (va % kPage || va < va_base() || (va - kV1Base) / kPage + count > _n) return false;
        for (uint32_t i = 0; i < count; ++i)
            if (bus[i] % kPage || bus[i] >> 32) return false;
        const uint64_t first = (va - kV1Base) / kPage;
        for (uint32_t i = 0; i < count; ++i) _t[first + i] = abi::cpu_to_le32(static_cast<uint32_t>(bus[i]));
        return true;
    }
    void unmap(uint64_t va, uint64_t bytes) {
        if (va < va_base()) return;
        for (uint64_t i = (va - kV1Base) / kPage; i < (va - kV1Base + bytes + kPage - 1) / kPage && i < _n; ++i)
            _t[i] = abi::cpu_to_le32(_safe);
    }
    bool translate(uint64_t va, uint64_t& bus) const {
        if (va < va_base() || va >= va_limit()) return false;
        bus = abi::le32_to_cpu(_t[(va - kV1Base) / kPage]) + va % kPage;
        return true;
    }

private:
    uint32_t* _t = nullptr;
    uint64_t _bus = 0;
    uint32_t _n = 0, _safe = 0;
};

// Version 2, Linux etnaviv_iommu_v2.c: 1024 master entries of 4 MiB, each a slave table of 1024 4 KiB pages.
// Entries hold bits 31:12 of the bus address and bits 39:32 in 11:4. Slave tables are made when first needed.
class MmuV2 {
public:
    // alloc: a zeroed table page below 4 GiB (the master entry has no high address bits); false when none is left
    using Alloc = bool (*)(void* ctx, TablePage& out);

    bool init(Alloc alloc, void* ctx) {
        _alloc = alloc, _ctx = ctx;
        if (!_stlb.resize(1024) || !alloc(ctx, _mtlb) || _mtlb.bus >> 32) return false;
        for (TablePage& p : _stlb) p = {};
        for (uint32_t i = 0; i < 1024; ++i) _mtlb.cpu[i] = abi::cpu_to_le32(mmu2::kPteException);
        return true;
    }
    // Page 0 stays unmapped so that null addresses fault
    uint64_t va_base() const { return kPage; }
    uint64_t va_limit() const { return uint64_t{1} << 32; }
    uint64_t mtlb_bus() const { return _mtlb.bus; }
    // Table pages made so far, for the owner to free with the MMU
    template <class F> void for_each_page(F f) const {
        f(_mtlb);
        for (const TablePage& p : _stlb)
            if (p.cpu) f(p);
    }

    static uint32_t pte(uint64_t bus, bool writable) {
        return static_cast<uint32_t>(bus & 0xfffff000u) | static_cast<uint32_t>(bus >> 32 & 0xffu) << 4 |
               mmu2::kPtePresent | (writable ? mmu2::kPteWritable : 0u);
    }
    bool map(uint64_t va, const uint64_t* bus, uint32_t count, bool writable) {
        if (va % kPage || va < va_base() || va + uint64_t{count} * kPage > va_limit()) return false;
        for (uint32_t i = 0; i < count; ++i)
            if (bus[i] % kPage || bus[i] >> 40) return false;
        for (uint32_t i = 0; i < count; ++i) {
            const uint64_t a = va + uint64_t{i} * kPage;
            uint32_t* s = slave(static_cast<uint32_t>(a >> 22), true);
            if (!s) return unmap(va, uint64_t{i} * kPage), false;
            s[a >> 12 & 1023u] = abi::cpu_to_le32(pte(bus[i], writable));
        }
        return true;
    }
    void unmap(uint64_t va, uint64_t bytes) {
        for (uint64_t a = va & ~uint64_t{kPage - 1}; a < va + bytes && a < va_limit(); a += kPage)
            if (uint32_t* s = slave(static_cast<uint32_t>(a >> 22), false)) s[a >> 12 & 1023u] = abi::cpu_to_le32(mmu2::kPteException);
    }
    bool translate(uint64_t va, uint64_t& bus, bool& writable) const {
        if (va >= va_limit() || !_stlb[va >> 22].cpu) return false;
        const uint32_t e = abi::le32_to_cpu(_stlb[va >> 22].cpu[va >> 12 & 1023u]);
        if (!(e & mmu2::kPtePresent)) return false;
        bus = (e & 0xfffff000u) | uint64_t{e >> 4 & 0xffu} << 32 | va % kPage;
        writable = e & mmu2::kPteWritable;
        return true;
    }

private:
    uint32_t* slave(uint32_t m, bool make) {
        TablePage& p = _stlb[m];
        if (!p.cpu && make) {
            if (!_alloc(_ctx, p) || p.bus >> 32) return p = {}, nullptr;
            for (uint32_t i = 0; i < 1024; ++i) p.cpu[i] = abi::cpu_to_le32(mmu2::kPteException);
            _mtlb.cpu[m] = abi::cpu_to_le32(static_cast<uint32_t>(p.bus) | mmu2::kPtePresent);
        }
        return p.cpu;
    }

    Alloc _alloc = nullptr;
    void* _ctx = nullptr;
    TablePage _mtlb;
    gpu::Vec<TablePage> _stlb;
};

} // namespace fb::viv
