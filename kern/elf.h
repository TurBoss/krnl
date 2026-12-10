#pragma once

#include "hal/hal.h"
#include "pmm.h"

namespace kern {

struct ElfLoadResult {
    bool ok;
    hal::VirtAddr entry;
    hal::VirtAddr max_vaddr;
    hal::PhysAddr pages[16];
    hal::VirtAddr vas[16];
    uint8_t flags[16];
    size_t page_count;
};

// Minimal word-size-agnostic ELF32/ELF64 static loader.
// Allocates physical pages from pmm, maps them into `aspace`, and copies PT_LOAD segments.
ElfLoadResult load_elf(const hal::HalOps& ops,
                       Pmm& pmm,
                       hal::AspaceId aspace,
                       const uint8_t* elf_data,
                       size_t elf_size);

} // namespace kern
