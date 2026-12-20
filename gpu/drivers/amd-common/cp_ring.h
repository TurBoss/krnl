// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// Shared AMD PM4 CP ring buffer emit, alignment, WPTR/RPTR, HDP flush & EOP fence helpers.
#pragma once

#include <stdint.h>

#include "abi/endian.h"
#include "drivers/common/gpu_util.h"
#include "drivers/common/pm4.h"

namespace fb::amd_common {

inline void cp_ring_emit(uintptr_t ring_va, uint32_t& wptr, uint32_t mask_dw, uint32_t dw) {
    auto* ring_mem = reinterpret_cast<volatile uint32_t*>(ring_va);
    ring_mem[wptr & mask_dw] = abi::cpu_to_le32(dw);
    wptr = (wptr + 1u) & mask_dw;
}

inline void cp_ring_pad_align(uintptr_t ring_va, uint32_t& wptr, uint32_t mask_dw, uint32_t align_mask) {
    while ((wptr & align_mask) != 0u) {
        cp_ring_emit(ring_va, wptr, mask_dw, pm4_type2());
    }
}

inline void cp_ring_clear(uintptr_t ring_va, uint32_t ring_dwords, uintptr_t wb_va, uint32_t wb_dwords = 64u) {
    auto* ring_mem = reinterpret_cast<volatile uint32_t*>(ring_va);
    for (uint32_t i = 0; i < ring_dwords; ++i) ring_mem[i] = abi::cpu_to_le32(pm4_type2());
    auto* wb = reinterpret_cast<volatile uint32_t*>(wb_va);
    for (uint32_t i = 0; i < wb_dwords; ++i) wb[i] = 0u;
}

inline uint32_t cp_ring_free_dwords(uint32_t rptr, uint32_t wptr, uint32_t mask_dw) {
    return (rptr - wptr - 1u) & mask_dw;
}

inline uint32_t cp_ring_wb_rptr(uintptr_t wb_va, uint32_t wb_rptr_idx, uint32_t mask_dw) {
    const auto* wb = reinterpret_cast<const volatile uint32_t*>(wb_va);
    return abi::le32_to_cpu(wb[wb_rptr_idx]) & mask_dw;
}

inline bool cp_ring_has_space(uintptr_t wb_va, uint32_t wb_rptr_idx, uint32_t wptr, uint32_t mask_dw, uint32_t need) {
    return cp_ring_free_dwords(cp_ring_wb_rptr(wb_va, wb_rptr_idx, mask_dw), wptr, mask_dw) >= need;
}

inline bool cp_ring_has_space_mmio(uintptr_t mmio, uintptr_t rptr_reg, uint32_t wptr, uint32_t mask_dw, uint32_t need) {
    const uint32_t mmio_rptr = mmio_r32(mmio, rptr_reg) & mask_dw;
    return cp_ring_free_dwords(mmio_rptr, wptr, mask_dw) >= need;
}

inline void cp_hdp_flush(uintptr_t mmio, uintptr_t mem_flush_reg,
                         uintptr_t reg_flush_reg, uintptr_t nonsurface_base_reg) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST); // write-combined BAR stores reach HDP first
    mmio_w32(mmio, mem_flush_reg, 1u);
    (void)mmio_r32(mmio, mem_flush_reg);
    (void)mmio_r32(mmio, reg_flush_reg);
    (void)mmio_r32(mmio, nonsurface_base_reg);
}

inline void cp_ring_commit_wptr(uintptr_t mmio, uintptr_t wptr_reg, uint32_t wptr, bool readback = false) {
    asm volatile("" ::: "memory");
    mmio_w32(mmio, wptr_reg, wptr);
    if (readback) (void)mmio_r32(mmio, wptr_reg);
}

inline bool cp_ring_fence_done(uintptr_t wb_va, uint32_t wb_fence_idx, uint32_t seq) {
    const auto* wb = reinterpret_cast<const volatile uint32_t*>(wb_va);
    return abi::le32_to_cpu(wb[wb_fence_idx]) >= seq;
}

} // namespace fb::amd_common
