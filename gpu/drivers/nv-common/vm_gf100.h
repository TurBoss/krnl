// NVIDIA GF100 family (Fermi, Kepler) memory: VRAM sizing, LTC tag RAM, big-page GPU page tables and BAR1 checks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-common/gpu.h"

namespace fb::nv::gf100 {

// One shared GPU VM: VRAM is mapped linearly (kind 0) at kVmBase and, for the BAR1-visible part, again through
// the block-linear color and depth kinds so gpu-srv BOs can be used as textures, render targets and zeta.
inline constexpr uint64_t kVmBlBase = 0x2000000000ull; // block-linear color alias (kind 0xfe) of BAR1
inline constexpr uint64_t kVmZ16Base = 0x4000000000ull;
inline constexpr uint64_t kVmZ24Base = 0x6000000000ull;
inline constexpr uint64_t kVmZ32FBase = 0x8000000000ull;
inline constexpr uint64_t kVmZ32S8Base = 0xa000000000ull;
// storage kinds of envytools gf100_vm.xml (uncompressed), the same on GF100 and GK104
inline constexpr uint32_t kKindPitch = 0x00, kKindZ16 = 0x01, kKindZ24S8 = 0x11, kKindZ32F = 0x7b, kKindZ32S8 = 0xc3,
                          kKindBlColor = 0xfe;

// 128 KiB big pages (0x100c80 bit 0 clear): one PDE spans 128 MiB through a 1024-entry LPT (envytools gf100_vm.xml).
inline constexpr uint64_t kBigPage = 128 * 1024;
inline constexpr uint64_t kPdeSpan = 128ull << 20;
inline constexpr uint64_t kPdSize = 8192 * 8, kLptSize = 1024 * 8;

// PTE: valid, address >> 12 in bits 31:4, storage kind in bits 43:36, VRAM aperture 0.
constexpr uint64_t pte(uint64_t vram, uint32_t kind) { return (vram >> 8) | (uint64_t{kind} << 36) | 1; }
// PDE with only the big-page table, VRAM aperture 1.
constexpr uint64_t pde_lpt(uint64_t lpt) { return 1 | (lpt >> 8); }

// VRAM as the FB partitions report it: the uniform part from 0, the rest of mixed-density boards above 8 GiB.
struct Vram {
    uint64_t lower = 0;
    uint64_t upper_base = 0, upper_size = 0;
    uint32_t ltc_nr = 0; // one LTC per enabled FBP
};
// per_fbpa: sizes are per FB partition (GF108 and later, 0x02243c FBPAs in all); GF100 has one per FBP.
Vram probe_vram(const Mmio& m, bool per_fbpa);

void wr64(Gpu& g, uint64_t vram, uint64_t v);
// type bit 0 all pages, bit 1 all PDBs, bit 2 hub only; false on a timeout.
bool invalidate(const Mmio& m, const Mem& pd, uint32_t type);
// Instance block VM fields at 0x200: page directory and the VA limit.
void join(Gpu& g, const Mem& inst, const Mem& pd, uint64_t limit);
// Maps [va, va + len) to VRAM through big pages, allocating one LPT per PDE on demand from gpu_heap.
bool map_big(Gpu& g, const Mem& pd, uint64_t va, uint64_t vram, uint64_t len, uint32_t kind);
// Compression tag RAM for ltc_nr LTCs; returns the 0x17e8d4 tag base, 0 when VRAM is short.
uint32_t ltc_tag_ram(Gpu& g, uint32_t ltc_nr);
// Before 0x1704 is enabled BAR1 is expected to be a linear window onto VRAM.
bool bar1_is_linear(Gpu& g);

} // namespace fb::nv::gf100
