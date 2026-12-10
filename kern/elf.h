#pragma once

#include "hal/hal.h"
#include "pmm.h"

namespace kern {

struct ElfLoadResult {
    bool ok;
    bool is_pie;
    hal::VirtAddr load_bias;
    hal::VirtAddr entry;
    hal::VirtAddr max_vaddr;
    hal::PhysAddr pages[16];
    hal::VirtAddr vas[16];
    uint8_t flags[16];
    size_t page_count;
};

// Minimal word-size-agnostic ELF32/ELF64 static & PIE (ET_DYN) loader.
// Allocates physical pages from pmm, maps them into `aspace`, copies PT_LOAD segments,
// and applies PT_DYNAMIC relative relocations when loading ET_DYN at `pie_bias`.
ElfLoadResult load_elf(const hal::HalOps& ops,
                       Pmm& pmm,
                       hal::AspaceId aspace,
                       const uint8_t* elf_data,
                       size_t elf_size,
                       hal::VirtAddr pie_bias = 0);

} // namespace kern
