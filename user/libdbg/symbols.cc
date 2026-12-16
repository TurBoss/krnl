// Symbol table of a program file
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libdbg/symbols.h"

#include "libc/fcntl.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace dbg {

namespace {

#if __SIZEOF_POINTER__ == 8
struct Ehdr {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
struct Phdr {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
};
struct Shdr {
    uint32_t name, type;
    uint64_t flags, addr, offset, size;
    uint32_t link, info;
    uint64_t addralign, entsize;
};
struct Sym {
    uint32_t name;
    uint8_t info, other;
    uint16_t shndx;
    uint64_t value, size;
};
constexpr uint8_t kClass = 2;
#else
struct Ehdr {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version, entry, phoff, shoff, flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
struct Phdr {
    uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
};
struct Shdr {
    uint32_t name, type, flags, addr, offset, size, link, info, addralign, entsize;
};
struct Sym {
    uint32_t name, value, size;
    uint8_t info, other;
    uint16_t shndx;
};
constexpr uint8_t kClass = 1;
#endif
constexpr uint32_t kLoad = 1, kExecutable = 1, kSymtab = 2;
constexpr uint8_t kNoType = 0, kObject = 1, kFunction = 2;

class File {
public:
    explicit File(const char* path) : fd_(open(path, O_RDONLY)) {}
    ~File() {
        if (fd_ >= 0) close(fd_);
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    template <class T> bool read(usr::Vec<T>& out, uint64_t offset, size_t count) {
        if (count > SIZE_MAX / sizeof(T) || !out.resize(count)) return false;
        auto* p = reinterpret_cast<char*>(out.data());
        for (size_t done = 0, len = count * sizeof(T); done < len;) {
            const ssize_t n = pread(fd_, p + done, len - done, static_cast<size_t>(offset) + done);
            if (n <= 0) return false;
            done += static_cast<size_t>(n);
        }
        return true;
    }

private:
    int fd_;
};

} // namespace

bool Symbols::load(const char* path, uint64_t code_lo, uint64_t code_hi) {
    syms_.clear();
    names_.clear();
    File file(path);
    usr::Vec<Ehdr> head;
    if (!file.read(head, 0, 1)) return false;
    const Ehdr& eh = head[0];
    if (memcmp(eh.ident, "\x7f" "ELF", 4) != 0 || eh.ident[4] != kClass || eh.shentsize != sizeof(Shdr) || eh.phentsize != sizeof(Phdr)) return false;
    usr::Vec<Phdr> segments;
    usr::Vec<Shdr> sections;
    if (!file.read(segments, eh.phoff, eh.phnum) || !file.read(sections, eh.shoff, eh.shnum)) return false;
    uint64_t first = UINT64_MAX, end = 0;
    for (const Phdr& p : segments) {
        if (p.type != kLoad || (p.flags & kExecutable) == 0) continue;
        if (p.vaddr < first) first = p.vaddr;
        if (p.vaddr + p.memsz > end) end = p.vaddr + p.memsz;
    }
    if (end - first != code_hi - code_lo) return false;
    const uint64_t moved = code_lo - first;

    for (const Shdr& s : sections) {
        usr::Vec<Sym> table;
        if (s.type != kSymtab || s.link >= sections.size() || !file.read(table, s.offset, static_cast<size_t>(s.size / sizeof(Sym)))) continue;
        const size_t base = names_.size();
        usr::Vec<char> strings;
        const Shdr& str = sections[s.link];
        if (!file.read(strings, str.offset, static_cast<size_t>(str.size)) || strings.empty()) continue;
        strings.back() = '\0';
        if (!names_.append(strings.data(), strings.size())) return false;
        for (const Sym& y : table) {
            const uint8_t type = y.info & 15u;
            if ((type != kNoType && type != kObject && type != kFunction) || y.shndx == 0 || y.name >= strings.size()) continue;
            const char* name = &strings[y.name];
            if (name[0] == '\0' || name[0] == '$' || name[0] == '.') continue; // marks of the assembler
            uint8_t entry = 0;
#if defined(__powerpc64__)
            entry = static_cast<uint8_t>((1u << (y.other >> 5)) >> 2 << 2);
#endif
            if (!syms_.push({y.value + moved, y.size, static_cast<uint32_t>(base + y.name), entry})) return false;
        }
    }
    return !syms_.empty();
}

bool Symbols::find(const char* name, uint64_t& addr) const {
    for (const Symbol& s : syms_) {
        if (strcmp(&names_[s.name], name) != 0) continue;
        addr = s.addr + s.entry;
        return true;
    }
    return false;
}

const char* Symbols::name_of(uint64_t addr, uint64_t& offset) const {
    const Symbol* best = nullptr;
    for (const Symbol& s : syms_)
        if (s.addr <= addr && (s.size == 0 || addr - s.addr < s.size) && (!best || s.addr > best->addr)) best = &s;
    if (!best) return nullptr;
    offset = addr - best->addr;
    return &names_[best->name];
}

} // namespace dbg
