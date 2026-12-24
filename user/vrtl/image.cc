// vrtl: a file of a guest in memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "image.h"

#include "abi/elf.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/stat.h"
#include "libc/unistd.h"

namespace vrtl {

Image::~Image() { free(data); }

bool Image::read(const char* path) {
    errno = 0;
    const int fd = open(path, O_RDONLY);
    struct stat st{};
    if (fd >= 0 && fstat(fd, &st) == 0 && st.st_size > 0) {
        data = static_cast<uint8_t*>(malloc(static_cast<size_t>(st.st_size)));
        while (data && size < static_cast<size_t>(st.st_size)) {
            const ssize_t n = ::read(fd, data + size, static_cast<size_t>(st.st_size) - size);
            if (n <= 0) break;
            size += static_cast<size_t>(n);
        }
    }
    const int error = errno;
    if (fd >= 0) close(fd);
    if (data && size == static_cast<size_t>(st.st_size)) return true;
    fprintf(stderr, "vrtl: cannot read %s: %s\n", path, error ? strerror(error) : "no data");
    return false;
}

// The segments of a 64-bit ELF kernel at their physical addresses
bool Image::load_elf(Vm& vm, uint64_t& entry, uint64_t& end) const {
    abi::elf::Elf64Ehdr h{};
    constexpr uint8_t kClass64 = 2;
    if (size < sizeof(h)) return false;
    memcpy(&h, data, sizeof(h));
    if (memcmp(h.e_ident, "\x7F" "ELF", 4) != 0 || h.e_ident[4] != kClass64 || h.e_phentsize != sizeof(abi::elf::Elf64Phdr) || h.e_phoff > size || h.e_phnum > (size - h.e_phoff) / sizeof(abi::elf::Elf64Phdr)) return false;
    entry = h.e_entry, end = 0;
    for (uint32_t i = 0; i < h.e_phnum; ++i) {
        abi::elf::Elf64Phdr p{};
        memcpy(&p, data + h.e_phoff + i * sizeof(p), sizeof(p));
        if (p.p_type != abi::elf::kPtLoad || !p.p_memsz) continue;
        if (p.p_filesz > p.p_memsz || p.p_offset > size || p.p_filesz > size - p.p_offset || !vm.zero(p.p_paddr, p.p_memsz) || !vm.copy_to(p.p_paddr, data + p.p_offset, p.p_filesz)) {
            fprintf(stderr, "vrtl: the kernel does not fit the memory at %llx\n", static_cast<unsigned long long>(p.p_paddr));
            return false;
        }
        if (p.p_paddr + p.p_memsz > end) end = p.p_paddr + p.p_memsz;
        if (h.e_entry >= p.p_vaddr && h.e_entry - p.p_vaddr < p.p_memsz) entry = h.e_entry - p.p_vaddr + p.p_paddr;
    }
    return end != 0;
}

} // namespace vrtl
