// Intel Gen8 to Gen11 per-process GTT: 4-level, 48-bit page tables in the IA32e layout
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// BDW vol 5 Memory Views (PML4E, PDPE, PDE, PTE for 4KB Page). Entries nobody mapped lead to a scratch page through
// scratch tables of each level, so that stray accesses read zeros instead of faulting.

#pragma once

#include "core/vec.h"

#include <stddef.h>
#include <stdint.h>

namespace fb::gen8 {

inline constexpr uint64_t kPteP = 1u << 0, kPteRw = 1u << 1, kPtePwt = 1u << 3, kPtePcd = 1u << 4, kPtePat = 1u << 7;
inline constexpr uint64_t kPteAddr = 0x0000007ffffff000ull; // bits 38:12
inline constexpr uint32_t kPtLevels = 4, kPtEntries = 512;
inline constexpr uint64_t kPpgttBytes = 1ull << 48;

// A 4 KiB page that holds a table: bus address for the GPU, mapping for the CPU
struct PtPage {
    uint64_t bus = 0;
    uint8_t* cpu = nullptr;
};

// Where tables come from; flush makes CPU writes visible to the GPU (no-op with a shared LLC).
struct PtSource {
    void* ctx = nullptr;
    bool (*get)(void* ctx, PtPage& page) = nullptr;
    void (*flush)(void* ctx, const uint8_t* p, size_t bytes) = nullptr;
};

class Ppgtt {
public:
    // pte_scratch: entry of the scratch page; pde_flags: bits of entries that point to tables
    bool init(const PtSource& src, uint64_t pte_scratch, uint64_t pde_flags);
    bool ready() const { return root_ != nullptr; }
    uint64_t root_bus() const; // PML4, for the context's PDP0
    bool map(uint64_t va, uint64_t pte);          // one 4 KiB page
    void unmap(uint64_t va);                      // back to the scratch page
    uint64_t lookup(uint64_t va) const;           // the PTE, or the scratch one
    uint64_t pages() const { return pages_; }     // tables in use

private:
    struct Node {
        PtPage page;
        gpu::Vec<Node*> sub; // empty in page tables
    };
    static uint32_t index(uint64_t va, uint32_t level) { return static_cast<uint32_t>(va >> (12 + 9 * level)) & 511; }
    Node* table(uint32_t level); // filled with the scratch entry below
    void put(Node& n, uint32_t i, uint64_t v);
    uint64_t get(const Node& n, uint32_t i) const;

    PtSource src_;
    Node* root_ = nullptr;
    uint64_t scratch_[kPtLevels]{}; // entry that fills a table of each level, 0: page tables
    uint64_t pde_flags_ = 0, pages_ = 0;
};

} // namespace fb::gen8
