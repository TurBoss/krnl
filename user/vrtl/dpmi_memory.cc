// vrtl: DPMI: memory above the first megabyte
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "dos.h"
#include "dpmi.h"

#include "libc/string.h"

namespace vrtl {

constexpr uint32_t kPageBytes = 4096;
enum : uint16_t { kUnsupported = 0x8001, kNoMemoryLeft = 0x8013, kBadHandle = 0x8023 };

uint32_t Dpmi::allocate_memory(uint32_t bytes) {
    if (bytes == 0 || bytes > vm_.ram_size()) return 0;
    bytes = (bytes + kPageBytes - 1u) & ~(kPageBytes - 1u);
    uint32_t at = kRealMemory;
    size_t i = 0;
    for (; i < blocks_.size() && blocks_[i].base - at < bytes; ++i) at = blocks_[i].base + blocks_[i].size;
    if (i == blocks_.size() && vm_.ram_size() - at < bytes) return 0;
    blocks_.insert(blocks_.begin() + static_cast<ptrdiff_t>(i), Block{at, bytes});
    return at;
}

bool Dpmi::free_memory(uint32_t base) {
    for (size_t i = 0; i < blocks_.size(); ++i)
        if (blocks_[i].base == base) return blocks_.erase(blocks_.begin() + static_cast<ptrdiff_t>(i)), true;
    return false;
}

uint32_t Dpmi::largest_memory() const {
    uint32_t at = kRealMemory, largest = 0;
    for (const Block& b : blocks_) {
        if (b.base - at > largest) largest = b.base - at;
        at = b.base + b.size;
    }
    const uint32_t last = static_cast<uint32_t>(vm_.ram_size()) - at;
    return last > largest ? last : largest;
}

// Functions 05xxh and 08xxh
uint16_t Dpmi::memory(abi::VmRegs& g) {
    auto pair = [](uint64_t high, uint64_t low) { return static_cast<uint32_t>(high << 16) | static_cast<uint32_t>(low & 0xFFFFu); };
    auto set_pair = [](uint64_t& high, uint64_t& low, uint32_t v) { high = (high & ~0xFFFFull) | v >> 16, low = (low & ~0xFFFFull) | (v & 0xFFFFu); };
    switch (g.rax & 0xFFFFu) {
    case 0x0500: {
        const uint32_t largest = largest_memory(), pages = largest / kPageBytes, all = static_cast<uint32_t>(vm_.ram_size() / kPageBytes);
        uint32_t info[12];
        for (uint32_t& i : info) i = ~0u;
        info[0] = largest, info[1] = info[2] = pages, info[3] = info[4] = info[6] = all, info[5] = info[7] = pages, info[8] = 0;
        return vm_.put(address(g.es.selector, reach(g.rdi)), info) ? 0 : 0x8021;
    }
    case 0x0501: {
        const uint32_t at = allocate_memory(pair(g.rbx, g.rcx));
        if (!at) return kNoMemoryLeft;
        set_pair(g.rbx, g.rcx, at), set_pair(g.rsi, g.rdi, at);
        return 0;
    }
    case 0x0502: return free_memory(pair(g.rsi, g.rdi)) ? 0 : kBadHandle;
    case 0x0503: {
        const uint32_t from = pair(g.rsi, g.rdi), bytes = pair(g.rbx, g.rcx);
        for (const Block b : blocks_) {
            if (b.base != from) continue;
            free_memory(from);
            const uint32_t to = allocate_memory(bytes);
            if (!to) return blocks_.clear(), kNoMemoryLeft;
            memmove(vm_.at(to, 1), vm_.at(from, 1), b.size < bytes ? b.size : bytes);
            set_pair(g.rbx, g.rcx, to), set_pair(g.rsi, g.rdi, to);
            return 0;
        }
        return kBadHandle;
    }
    case 0x0800: return 0; // linear addresses are physical ones: BX:CX stays
    case 0x0801: return 0;
    default: return kUnsupported;
    }
}

// Functions 01xxh
uint16_t Dpmi::dos_memory(abi::VmRegs& g) {
    auto low = [](uint64_t& r, uint32_t v) { r = (r & ~0xFFFFull) | (v & 0xFFFFu); };
    const uint32_t paragraphs = g.rbx & 0xFFFFu, bytes = paragraphs * 16u;
    uint16_t largest = 0;
    if ((g.rax & 0xFFu) == 0) {
        const uint16_t segment = dos_.allocate(paragraphs, dos_.psp(), largest);
        if (!segment) return low(g.rbx, largest), uint16_t{8};
        const uint32_t n = (bytes + 0xFFFFu) >> 16;
        const uint16_t s = allocate_selectors(n ? n : 1u);
        if (!s) return dos_.release(segment), uint16_t{0x8011};
        for (uint32_t i = 0; i < n; ++i) { // one for each 64 KiB, and the first for all
            const uint32_t left = bytes - (i << 16);
            table_[(s >> 3) + i] = make((static_cast<uint32_t>(segment) << 4) + (i << 16), (i && left > 0x10000u ? 0x10000u : left) - 1u, hw::kSegData16);
            update(s + i * 8u);
        }
        low(g.rax, segment), low(g.rdx, s);
        return 0;
    }
    const uint64_t* d = descriptor(static_cast<uint32_t>(g.rdx));
    if (!d) return 9;
    const uint16_t segment = static_cast<uint16_t>(base(*d) >> 4);
    if ((g.rax & 0xFFu) == 1) {
        if (const uint16_t error = dos_.release(segment)) return error;
        for (uint32_t i = static_cast<uint32_t>(g.rdx & 0xFFFFu) >> 3, at = base(*d); i < table_.size() && used_[i] && base(table_[i]) == at; ++i, at += 0x10000u) {
            table_[i] = 0, used_[i] = 0;
            update(i << 3);
        }
        return 0;
    }
    if ((g.rax & 0xFFu) == 2) {
        if (bytes > 0x10000u) return 8; // needs more selectors behind this one
        if (const uint16_t error = dos_.resize(segment, paragraphs, largest)) return low(g.rbx, largest), error;
        uint64_t& entry = *descriptor(static_cast<uint32_t>(g.rdx));
        set_limit(entry, bytes ? bytes - 1u : 0u);
        update(static_cast<uint32_t>(g.rdx));
        return 0;
    }
    return kUnsupported;
}

} // namespace vrtl
