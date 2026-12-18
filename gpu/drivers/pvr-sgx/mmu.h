// PowerVR SGX two-level MMU (1024 PDEs x 1024 PTEs, 4 KiB pages)
// Bus- and OS-agnostic: physical page allocation is injected via callback.
// Ported from the open-source GMA500 / SGX535 driver.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "drivers/pvr-sgx/regs.h"
#include <stddef.h>
#include <stdint.h>

namespace pvr::sgx {

constexpr uint32_t kMmuPdes      = 1024u;
constexpr uint32_t kMmuPtes      = 1024u;
constexpr uint32_t kMmuPageBytes = 4096u;
constexpr uint32_t kMmuPteShift  = 12u;
constexpr uint32_t kMmuPdeShift  = 22u;

constexpr uint32_t kPteValid     = 0x0001u;
constexpr uint32_t kPteWo        = 0x0002u;
constexpr uint32_t kPteRo        = 0x0004u;
constexpr uint32_t kPteCached    = 0x0008u;

inline uint32_t mmu_pde_of(uint32_t va) { return (va >> kMmuPdeShift) & (kMmuPdes - 1u); }
inline uint32_t mmu_pte_of(uint32_t va) { return (va >> kMmuPteShift) & (kMmuPtes - 1u); }

inline uint32_t make_pte(uint32_t phys_addr, bool cached = false, bool ro = false, bool wo = false) {
    uint32_t pte = (phys_addr & 0xFFFFF000u) | kPteValid;
    if (cached) pte |= kPteCached;
    if (ro)     pte |= kPteRo;
    if (wo)     pte |= kPteWo;
    return pte;
}

struct MmuAllocOps {
    void* ctx = nullptr;
    bool (*alloc_page)(void* ctx, uint32_t& out_pa, uintptr_t& out_va) = nullptr;
    void (*free_page)(void* ctx, uintptr_t va) = nullptr;
    void (*cache_clean)(void* ctx, const void* addr, size_t bytes) = nullptr;
};

class Mmu {
public:
    bool init(const MmuAllocOps& ops) {
        ops_ = ops;
        pd_va_ = 0;
        pd_pa_ = 0;
        for (uint32_t i = 0; i < kMmuPdes; ++i) {
            pt_va_[i] = 0;
            pt_pa_[i] = 0;
        }
        if (!ops_.alloc_page) return false;
        if (!ops_.alloc_page(ops_.ctx, pd_pa_, pd_va_)) return false;
        zero_page(pd_va_);
        clean_range(pd_va_, kMmuPageBytes);
        return true;
    }

    void teardown() {
        if (!ops_.free_page) return;
        for (uint32_t i = 0; i < kMmuPdes; ++i) {
            if (pt_va_[i]) {
                ops_.free_page(ops_.ctx, pt_va_[i]);
                pt_va_[i] = 0;
                pt_pa_[i] = 0;
            }
        }
        if (pd_va_) {
            ops_.free_page(ops_.ctx, pd_va_);
            pd_va_ = 0;
            pd_pa_ = 0;
        }
    }

    uint32_t pd_phys() const { return pd_pa_; }
    bool valid() const { return pd_va_ != 0 && pd_pa_ != 0; }

    bool map_page(uint32_t gpu_va, uint32_t phys_addr, bool cached = false) {
        if (!valid()) return false;
        const uint32_t pde = mmu_pde_of(gpu_va);
        const uint32_t pte_idx = mmu_pte_of(gpu_va);
        if (!ensure_pt(pde)) return false;

        auto* pt = reinterpret_cast<volatile uint32_t*>(pt_va_[pde]);
        pt[pte_idx] = abi::cpu_to_le32(make_pte(phys_addr, cached));
        clean_range(pt_va_[pde] + static_cast<uintptr_t>(pte_idx) * 4u, 4u);
        return true;
    }

    void unmap_page(uint32_t gpu_va) {
        if (!valid()) return;
        const uint32_t pde = mmu_pde_of(gpu_va);
        if (!pt_va_[pde]) return;
        const uint32_t pte_idx = mmu_pte_of(gpu_va);
        auto* pt = reinterpret_cast<volatile uint32_t*>(pt_va_[pde]);
        pt[pte_idx] = 0u;
        clean_range(pt_va_[pde] + static_cast<uintptr_t>(pte_idx) * 4u, 4u);
    }

    bool map_range(uint32_t gpu_va, uint32_t phys_base, uint32_t bytes, bool cached = false) {
        const uint32_t pages = (bytes + kMmuPageBytes - 1u) >> kMmuPteShift;
        for (uint32_t i = 0; i < pages; ++i) {
            if (!map_page(gpu_va + i * kMmuPageBytes, phys_base + i * kMmuPageBytes, cached)) {
                return false;
            }
        }
        return true;
    }

private:
    static void zero_page(uintptr_t va) {
        auto* p = reinterpret_cast<volatile uint32_t*>(va);
        for (uint32_t i = 0; i < kMmuPtes; ++i) p[i] = 0u;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }

    void clean_range(uintptr_t va, size_t bytes) const {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (ops_.cache_clean) {
            ops_.cache_clean(ops_.ctx, reinterpret_cast<const void*>(va), bytes);
        }
    }

    bool ensure_pt(uint32_t pde) {
        if (pt_va_[pde]) return true;
        uint32_t pa = 0;
        uintptr_t va = 0;
        if (!ops_.alloc_page(ops_.ctx, pa, va)) return false;
        zero_page(va);
        clean_range(va, kMmuPageBytes);
        pt_va_[pde] = va;
        pt_pa_[pde] = pa;
        auto* pd = reinterpret_cast<volatile uint32_t*>(pd_va_);
        pd[pde] = abi::cpu_to_le32((pa & 0xFFFFF000u) | kPteValid);
        clean_range(pd_va_ + static_cast<uintptr_t>(pde) * 4u, 4u);
        return true;
    }

    MmuAllocOps ops_{};
    uintptr_t   pd_va_ = 0;
    uint32_t    pd_pa_ = 0;
    uintptr_t   pt_va_[kMmuPdes]{};
    uint32_t    pt_pa_[kMmuPdes]{};
};

} // namespace pvr::sgx
