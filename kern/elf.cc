#include "elf.h"

namespace kern {

namespace {

constexpr uint32_t kPtLoad = 1;
constexpr uint32_t kPfX = 1u << 0;
constexpr uint32_t kPfW = 1u << 1;
constexpr uint32_t kPfR = 1u << 2;

struct Elf32Ehdr {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
};

struct Elf32Phdr {
    uint32_t p_type;
    uint32_t p_offset;
    uint32_t p_vaddr;
    uint32_t p_paddr;
    uint32_t p_filesz;
    uint32_t p_memsz;
    uint32_t p_flags;
    uint32_t p_align;
};

struct Elf64Ehdr {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
};

struct Elf64Phdr {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
};

bool load_segment(const hal::HalOps& ops,
                  Pmm& pmm,
                  hal::AspaceId aspace,
                  const uint8_t* elf_data,
                  size_t elf_size,
                  uint64_t p_offset,
                  uint64_t p_vaddr,
                  uint64_t p_filesz,
                  uint64_t p_memsz,
                  uint32_t p_flags,
                  ElfLoadResult& res) {
    if (p_memsz == 0 || p_filesz > p_memsz || p_offset + p_filesz > elf_size) {
        return false;
    }

    // Enforce W^X: reject ELF segments that are simultaneously writable and executable.
    if ((p_flags & kPfW) && (p_flags & kPfX)) {
        return false;
    }

    uint32_t map_flags = 0;
    if (p_flags & kPfR) map_flags |= hal::kMapRead;
    if (p_flags & kPfW) map_flags |= hal::kMapWrite;
    if (p_flags & kPfX) map_flags |= hal::kMapExec;

    const uint64_t seg_start = p_vaddr & ~0xFFFULL;
    const uint64_t seg_end = (p_vaddr + p_memsz + 0xFFFULL) & ~0xFFFULL;

    for (uint64_t page_va = seg_start; page_va < seg_end; page_va += 4096) {
        const hal::PhysAddr pa = pmm.alloc_page();
        if (pa == 0) {
            return false;
        }
        ops.phys_zero(pa, 4096);
        if (!ops.aspace_map_page(aspace, static_cast<hal::VirtAddr>(page_va), pa, map_flags)) {
            return false;
        }
        if (res.page_count < 16) {
            res.pages[res.page_count] = pa;
            res.vas[res.page_count] = static_cast<hal::VirtAddr>(page_va);
            res.flags[res.page_count] = static_cast<uint8_t>(map_flags);
            ++res.page_count;
        }

        // Copy overlapping file bytes into this physical page.
        const uint64_t file_start = p_vaddr;
        const uint64_t file_end = p_vaddr + p_filesz;
        const uint64_t copy_lo = page_va > file_start ? page_va : file_start;
        const uint64_t copy_hi = (page_va + 4096) < file_end ? (page_va + 4096) : file_end;
        if (copy_hi > copy_lo) {
            const size_t page_off = static_cast<size_t>(copy_lo - page_va);
            const size_t file_off = static_cast<size_t>(p_offset + (copy_lo - p_vaddr));
            const size_t copy_len = static_cast<size_t>(copy_hi - copy_lo);
            ops.phys_write(pa + page_off, elf_data + file_off, copy_len);
        }
    }

    if (seg_end > res.max_vaddr) {
        res.max_vaddr = static_cast<hal::VirtAddr>(seg_end);
    }
    return true;
}

} // namespace

ElfLoadResult load_elf(const hal::HalOps& ops,
                       Pmm& pmm,
                       hal::AspaceId aspace,
                       const uint8_t* elf_data,
                       size_t elf_size) {
    ElfLoadResult res{false, 0, 0, {}, {}, {}, 0};
    if (!elf_data || elf_size < 16) {
        return res;
    }
    if (elf_data[0] != 0x7F || elf_data[1] != 'E' || elf_data[2] != 'L' || elf_data[3] != 'F') {
        return res;
    }

    const uint8_t elf_class = elf_data[4];
    if (elf_class == 1 && sizeof(hal::Word) == 4) {
        if (elf_size < sizeof(Elf32Ehdr)) return res;
        const auto* eh = reinterpret_cast<const Elf32Ehdr*>(elf_data);
        for (uint16_t i = 0; i < eh->e_phnum; ++i) {
            const size_t off = eh->e_phoff + static_cast<size_t>(i) * eh->e_phentsize;
            if (off + sizeof(Elf32Phdr) > elf_size) return res;
            const auto* ph = reinterpret_cast<const Elf32Phdr*>(elf_data + off);
            if (ph->p_type != kPtLoad) continue;
            if (!load_segment(ops, pmm, aspace, elf_data, elf_size,
                              ph->p_offset, ph->p_vaddr, ph->p_filesz, ph->p_memsz,
                              ph->p_flags, res)) {
                return res;
            }
        }
        res.entry = static_cast<hal::VirtAddr>(eh->e_entry);
        res.ok = true;
        return res;
    }

    if (elf_class == 2 && sizeof(hal::Word) == 8) {
        if (elf_size < sizeof(Elf64Ehdr)) return res;
        const auto* eh = reinterpret_cast<const Elf64Ehdr*>(elf_data);
        for (uint16_t i = 0; i < eh->e_phnum; ++i) {
            const size_t off = static_cast<size_t>(eh->e_phoff) + static_cast<size_t>(i) * eh->e_phentsize;
            if (off + sizeof(Elf64Phdr) > elf_size) return res;
            const auto* ph = reinterpret_cast<const Elf64Phdr*>(elf_data + off);
            if (ph->p_type != kPtLoad) continue;
            if (!load_segment(ops, pmm, aspace, elf_data, elf_size,
                              ph->p_offset, ph->p_vaddr, ph->p_filesz, ph->p_memsz,
                              ph->p_flags, res)) {
                return res;
            }
        }
        res.entry = static_cast<hal::VirtAddr>(eh->e_entry);
        res.ok = true;
        return res;
    }

    return res;
}

} // namespace kern
