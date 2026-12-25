// ELF loader interface and loaded-image descriptor
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hal/hal.h"
#include "page_array.h"
#include "pmm.h"

namespace kern {

struct ElfLoadResult {
    bool ok;
    bool is_pie;
    bool has_interp;
    bool no_mem;     // failed for want of a page
    uint16_t phent;
    uint16_t phnum;
    hal::VirtAddr load_bias;
    hal::VirtAddr entry;
    hal::VirtAddr phdr_va;
    hal::VirtAddr dynamic_va;
    hal::VirtAddr max_vaddr;
    hal::VirtAddr bss_start;
    hal::VirtAddr bss_end;
    hal::VirtAddr code_lo, code_hi; // span of executable segments, for fault backtraces
    char interp[64];
    PageArray pages;
};

// Minimal word-size-agnostic ELF32/ELF64 static & PIE (ET_DYN) loader.
// Allocates physical pages from pmm, maps them into `aspace`, copies PT_LOAD segments,
// and applies PT_DYNAMIC relative relocations when loading ET_DYN at `pie_bias`.
ElfLoadResult load_elf(const hal::HalOps& ops,
                       Pmm& pmm,
                       hal::AspaceId aspace,
                       const uint8_t* elf_data,
                       size_t elf_size,
                       hal::VirtAddr pie_bias = 0,
                       hal::VirtAddr user_vbase = 0,
                       hal::VirtAddr user_vsize = 0);

} // namespace kern
