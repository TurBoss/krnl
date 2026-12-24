// Apple Silicon AGX Unified Address Translator (UAT) 16 KiB 3-level page-table manager
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/endian.h"
#include "drivers/apple-agx/regs.h"

#ifdef KRNL_HOST_TEST
#include <stdlib.h>
#else
#include "common/hwio.h"
#include "usr/usr.h"
#endif

namespace fb::apple_agx::uat {

// ARMv8-style 16 KiB granule, 3-level translation covering 40-bit GPU virtual addresses:
//   - Page size: 16 KiB (1 << 14), offset bits [13:0]
//   - L3 table: 2048 entries (16 KiB), bits [24:14], each entry maps a 16 KiB page (table covers 32 MiB)
//   - L2 table: 2048 entries (16 KiB), bits [35:25], each entry points to an L3 table (table covers 64 GiB)
//   - L1 table: 2048 entries (16 KiB), bits [39:36] active for 40-bit VA (indices 0..15 cover 1 TiB;
//               indices 0..3 cover 256 GiB, full 16 KiB table holds 2048 descriptors)
constexpr uint32_t kPageShift       = 14u;
constexpr uint64_t kPageSize        = 1ULL << kPageShift; // 16384 bytes
constexpr uint64_t kPageMask        = kPageSize - 1ULL;
constexpr uint32_t kLevelBits       = 11u;
constexpr uint32_t kEntriesPerTable = 1u << kLevelBits;   // 2048 entries per 16 KiB table
constexpr uint32_t kIndexMask       = kEntriesPerTable - 1u;

constexpr uint32_t kL3Shift         = kPageShift;                     // 14 (16 KiB per leaf)
constexpr uint32_t kL2Shift         = kL3Shift + kLevelBits;          // 25 (32 MiB per L3 table)
constexpr uint32_t kL1Shift         = kL2Shift + kLevelBits;          // 36 (64 GiB per L2 table)
constexpr uint32_t kVaBits          = 40u;
constexpr uint64_t kVaLimit         = 1ULL << kVaBits;                // 1 TiB (40-bit VA space)
constexpr uint64_t kL3SpanBytes     = 1ULL << kL2Shift;               // 32 MiB
constexpr uint64_t kL2SpanBytes     = 1ULL << kL1Shift;               // 64 GiB

// TTB Allocation Table (TTBAT): 64 hardware contexts, 16 bytes per entry (TTBR0 user + TTBR1 kernel/fw)
constexpr uint32_t kMaxContexts      = 64u;
constexpr uint32_t kTtbatEntryBytes  = 16u;
constexpr uint32_t kTtbatBytes       = kMaxContexts * kTtbatEntryBytes;
constexpr uint64_t kTtbrValid        = 1ULL << 0;
constexpr uint64_t kTtbrAddrMask     = 0x0000FFFFFFFFC000ULL;

// ARMv8 16 KiB Stage-1 PTE descriptor bits
constexpr uint64_t kPteValid         = 1ULL << 0;
constexpr uint64_t kPteTable         = 1ULL << 1; // L1/L2 next-level table descriptor (VALID | TABLE)
constexpr uint64_t kPtePage          = 1ULL << 1; // L3 16 KiB page descriptor (VALID | PAGE)

constexpr uint32_t kPteAttrShift     = 2u;
constexpr uint64_t kPteAttrMask      = 7ULL << kPteAttrShift;
constexpr uint64_t pte_attr_idx(uint32_t idx) { return static_cast<uint64_t>(idx & 7u) << kPteAttrShift; }

// Standard UAT MAIR attribute indices
constexpr uint32_t kAttrNormal       = 0u; // Write-back cacheable normal memory
constexpr uint32_t kAttrDevice       = 1u; // Device-nGnRnE MMIO
constexpr uint32_t kAttrUncached     = 2u; // Normal non-cacheable
constexpr uint32_t kAttrShared       = 3u; // Coherent shared CPU/GPU memory

constexpr uint64_t kPteNs            = 1ULL << 5; // Non-secure

// Access permissions (AP[2:1] in bits [7:6])
constexpr uint64_t kPteApRwEl1       = 0ULL << 6; // Kernel/FW RW, user no access
constexpr uint64_t kPteApRwAll       = 1ULL << 6; // Kernel/FW RW, user RW
constexpr uint64_t kPteApRoEl1       = 2ULL << 6; // Kernel/FW RO, user no access
constexpr uint64_t kPteApRoAll       = 3ULL << 6; // Kernel/FW RO, user RO
constexpr uint64_t kPteApMask        = 3ULL << 6;

// Shareability (SH[1:0] in bits [9:8])
constexpr uint64_t kPteShNon         = 0ULL << 8;
constexpr uint64_t kPteShOuter       = 2ULL << 8;
constexpr uint64_t kPteShInner       = 3ULL << 8;
constexpr uint64_t kPteShMask        = 3ULL << 8;

constexpr uint64_t kPteAf            = 1ULL << 10; // Access Flag
constexpr uint64_t kPteOs            = 1ULL << 11; // nG / OS-managed bit
constexpr uint64_t kPtePxn           = 1ULL << 53; // Privileged Execute-Never
constexpr uint64_t kPteUxn           = 1ULL << 54; // Unprivileged Execute-Never
constexpr uint64_t kPteAddrMask      = 0x0000FFFFFFFFC000ULL; // Bits [47:14]

// Common attribute presets
constexpr uint64_t kAttrsUserRw =
    kPteApRwAll | kPteShInner | kPteAf | kPteOs | kPtePxn | kPteUxn | pte_attr_idx(kAttrShared);
constexpr uint64_t kAttrsUserRo =
    kPteApRoAll | kPteShInner | kPteAf | kPteOs | kPtePxn | kPteUxn | pte_attr_idx(kAttrShared);
constexpr uint64_t kAttrsUserExec =
    kPteApRoAll | kPteShInner | kPteAf | kPteOs | kPtePxn | pte_attr_idx(kAttrNormal);
constexpr uint64_t kAttrsKernelRw =
    kPteApRwEl1 | kPteShInner | kPteAf | kPtePxn | kPteUxn | pte_attr_idx(kAttrShared);
constexpr uint64_t kAttrsKernelUncached =
    kPteApRwEl1 | kPteShOuter | kPteAf | kPtePxn | kPteUxn | pte_attr_idx(kAttrUncached);

// Index extractors for 40-bit GPU VA
constexpr uint32_t l1_index(uint64_t va) { return static_cast<uint32_t>((va >> kL1Shift) & kIndexMask); }
constexpr uint32_t l2_index(uint64_t va) { return static_cast<uint32_t>((va >> kL2Shift) & kIndexMask); }
constexpr uint32_t l3_index(uint64_t va) { return static_cast<uint32_t>((va >> kL3Shift) & kIndexMask); }

// A zeroed 16 KiB-aligned page-table or TTBAT backing page
struct TablePage {
    uint64_t* cpu = nullptr;
    uint64_t  pa = 0u;
};

namespace detail {
inline void* meta_alloc(size_t bytes) {
#ifdef KRNL_HOST_TEST
    return ::malloc(bytes);
#else
    return usr::malloc(bytes);
#endif
}

inline void meta_free(void* p) {
#ifdef KRNL_HOST_TEST
    ::free(p);
#else
    usr::free(p);
#endif
}

inline void mmio_w32(uintptr_t addr, uint32_t val) {
#ifdef KRNL_HOST_TEST
    *reinterpret_cast<volatile uint32_t*>(addr) = abi::cpu_to_le32(val);
#else
    usr::mmio_le_w32(addr, val);
#endif
}

inline uint32_t mmio_r32(uintptr_t addr) {
#ifdef KRNL_HOST_TEST
    return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(addr));
#else
    return usr::mmio_le_r32(addr);
#endif
}
} // namespace detail

// 3-level 16 KiB UAT page-table tree for one GPU address space (TTBR0 or TTBR1)
class UatPageTable {
public:
    using AllocFn   = bool (*)(void* ctx, TablePage& out);
    using ReleaseFn = void (*)(void* ctx, const TablePage& page);

    UatPageTable() = default;
    UatPageTable(const UatPageTable&) = delete;
    UatPageTable& operator=(const UatPageTable&) = delete;
    ~UatPageTable() { destroy(); }

    bool init(AllocFn alloc, ReleaseFn release, void* ctx) {
        destroy();
        _alloc = alloc;
        _release = release;
        _ctx = ctx;
        _root = alloc_node(1u);
        return _root != nullptr;
    }

    void destroy() {
        if (_root) free_node(_root);
        _root = nullptr;
        _table_pages = 0u;
        _mapped_pages = 0u;
    }

    bool valid() const { return _root != nullptr; }
    uint64_t root_pa() const { return _root ? _root->page.pa : 0u; }
    size_t table_pages() const { return _table_pages; }
    size_t mapped_pages() const { return _mapped_pages; }
    uint32_t tlb_flushes() const { return _tlb_flushes; }

    // Map a single 16 KiB GPU virtual page to a 16 KiB physical page.
    bool map_page(uint64_t va, uint64_t pa, uint64_t attrs) {
        if (!_root) return false;
        if (((va | pa) & kPageMask) != 0u) return false;
        if (va >= kVaLimit || (pa & ~kPteAddrMask) != 0u) return false;

        Node* l2 = ensure_child(_root, l1_index(va), 2u);
        if (!l2) return false;
        Node* l3 = ensure_child(l2, l2_index(va), 3u);
        if (!l3) return false;

        const uint32_t idx3 = l3_index(va);
        const uint64_t prev = abi::le64_to_cpu(l3->page.cpu[idx3]);
        const uint64_t pte = (pa & kPteAddrMask) | (attrs & ~kPteAddrMask) | kPteValid | kPtePage;
        l3->page.cpu[idx3] = abi::cpu_to_le64(pte);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        if ((prev & kPteValid) == 0u) ++_mapped_pages;
        return true;
    }

    // Map a contiguous range of 16 KiB pages.
    bool map_range(uint64_t va, uint64_t pa, uint64_t bytes, uint64_t attrs) {
        if (((va | pa | bytes) & kPageMask) != 0u) return false;
        if (va >= kVaLimit || bytes > kVaLimit - va) return false;
        for (uint64_t off = 0u; off < bytes; off += kPageSize) {
            if (!map_page(va + off, pa + off, attrs)) return false;
        }
        return true;
    }

    // Unmap a single 16 KiB GPU virtual page. Returns true if it was previously mapped.
    bool unmap_page(uint64_t va) {
        if (!_root || (va & kPageMask) != 0u || va >= kVaLimit) return false;
        uint64_t* entry = find_leaf(va);
        if (!entry) return false;
        const uint64_t prev = abi::le64_to_cpu(*entry);
        if ((prev & kPteValid) == 0u) return false;
        *entry = 0u;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        if (_mapped_pages > 0u) --_mapped_pages;
        return true;
    }

    // Unmap a contiguous range of 16 KiB pages; returns number of pages unmapped.
    size_t unmap_range(uint64_t va, uint64_t bytes) {
        if (((va | bytes) & kPageMask) != 0u || va >= kVaLimit || bytes > kVaLimit - va) return 0u;
        size_t removed = 0u;
        for (uint64_t off = 0u; off < bytes; off += kPageSize) {
            if (unmap_page(va + off)) ++removed;
        }
        return removed;
    }

    // Walk L1 -> L2 -> L3 and translate a 40-bit GPU VA (including intra-page offset) to PA.
    bool translate(uint64_t va, uint64_t& out_pa, uint64_t* out_attrs = nullptr) const {
        if (!_root || va >= kVaLimit) return false;
        const uint32_t i1 = l1_index(va);
        const uint64_t d1 = abi::le64_to_cpu(_root->page.cpu[i1]);
        if ((d1 & (kPteValid | kPteTable)) != (kPteValid | kPteTable)) return false;
        const Node* l2 = _root->children ? _root->children[i1] : nullptr;
        if (!l2 || (d1 & kPteAddrMask) != l2->page.pa) return false;

        const uint32_t i2 = l2_index(va);
        const uint64_t d2 = abi::le64_to_cpu(l2->page.cpu[i2]);
        if ((d2 & (kPteValid | kPteTable)) != (kPteValid | kPteTable)) return false;
        const Node* l3 = l2->children ? l2->children[i2] : nullptr;
        if (!l3 || (d2 & kPteAddrMask) != l3->page.pa) return false;

        const uint32_t i3 = l3_index(va);
        const uint64_t d3 = abi::le64_to_cpu(l3->page.cpu[i3]);
        if ((d3 & (kPteValid | kPtePage)) != (kPteValid | kPtePage)) return false;

        out_pa = (d3 & kPteAddrMask) | (va & kPageMask);
        if (out_attrs) *out_attrs = d3 & ~kPteAddrMask;
        return true;
    }

    // Invalidate UAT TLB entries for one context or globally.
    bool flush_tlb(uintptr_t uat_mmio_va, uint32_t context_id = 0u, bool flush_all = true) {
        ++_tlb_flushes;
        if (!uat_mmio_va) return true;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        const uint32_t cmd = flush_all
            ? kUatTlbFlushAll
            : (kUatTlbFlushCtx | ((context_id & kUatTlbCtxMask) << kUatTlbCtxShift));
        detail::mmio_w32(uat_mmio_va + kRegUatTlbFlush, cmd);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        for (uint32_t spin = 0u; spin < 10000u; ++spin) {
            if ((detail::mmio_r32(uat_mmio_va + kRegUatTlbStatus) & kUatTlbBusy) == 0u) return true;
        }
        return false;
    }

private:
    struct Node {
        TablePage page{};
        Node**    children = nullptr; // allocated for L1 and L2 (2048 pointers)
    };

    Node* alloc_node(uint32_t level) {
        TablePage p{};
        if (!_alloc || !_alloc(_ctx, p) || !p.cpu || (p.pa & kPageMask) != 0u) return nullptr;
        __builtin_memset(p.cpu, 0, kPageSize);
        auto* n = static_cast<Node*>(detail::meta_alloc(sizeof(Node)));
        Node** kids = (level < 3u)
            ? static_cast<Node**>(detail::meta_alloc(kEntriesPerTable * sizeof(Node*)))
            : nullptr;
        if (!n || (level < 3u && !kids)) {
            detail::meta_free(n);
            detail::meta_free(kids);
            if (_release) _release(_ctx, p);
            return nullptr;
        }
        if (kids) __builtin_memset(kids, 0, kEntriesPerTable * sizeof(Node*));
        n->page = p;
        n->children = kids;
        ++_table_pages;
        return n;
    }

    void free_node(Node* n) {
        if (!n) return;
        if (n->children) {
            for (uint32_t i = 0u; i < kEntriesPerTable; ++i) {
                if (n->children[i]) free_node(n->children[i]);
            }
            detail::meta_free(n->children);
        }
        if (_release) _release(_ctx, n->page);
        detail::meta_free(n);
    }

    Node* ensure_child(Node* parent, uint32_t idx, uint32_t child_level) {
        if (!parent || !parent->children || idx >= kEntriesPerTable) return nullptr;
        if (!parent->children[idx]) {
            Node* c = alloc_node(child_level);
            if (!c) return nullptr;
            parent->children[idx] = c;
            const uint64_t desc = (c->page.pa & kPteAddrMask) | kPteValid | kPteTable;
            parent->page.cpu[idx] = abi::cpu_to_le64(desc);
            __atomic_thread_fence(__ATOMIC_RELEASE);
        }
        return parent->children[idx];
    }

    uint64_t* find_leaf(uint64_t va) const {
        const Node* l2 = (_root && _root->children) ? _root->children[l1_index(va)] : nullptr;
        const Node* l3 = (l2 && l2->children) ? l2->children[l2_index(va)] : nullptr;
        return l3 ? (l3->page.cpu + l3_index(va)) : nullptr;
    }

    Node*     _root = nullptr;
    AllocFn   _alloc = nullptr;
    ReleaseFn _release = nullptr;
    void*     _ctx = nullptr;
    size_t    _table_pages = 0u;
    size_t    _mapped_pages = 0u;
    uint32_t  _tlb_flushes = 0u;
};

// TTB Allocation Table (64 contexts, each with TTBR0 user root + TTBR1 kernel/fw root)
class Ttbat {
public:
    bool init(const TablePage& backing) {
        if (!backing.cpu || (backing.pa & kPageMask) != 0u) return false;
        _page = backing;
        __builtin_memset(_page.cpu, 0, kPageSize);
        return true;
    }

    bool valid() const { return _page.cpu != nullptr; }
    uint64_t pa() const { return _page.pa; }

    bool set_context(uint32_t ctx, uint64_t ttbr0_pa, uint64_t ttbr1_pa) {
        if (!valid() || ctx >= kMaxContexts) return false;
        if ((ttbr0_pa & kPageMask) != 0u || (ttbr1_pa & kPageMask) != 0u) return false;
        const uint64_t e0 = ttbr0_pa ? ((ttbr0_pa & kTtbrAddrMask) | kTtbrValid) : 0u;
        const uint64_t e1 = ttbr1_pa ? ((ttbr1_pa & kTtbrAddrMask) | kTtbrValid) : 0u;
        _page.cpu[ctx * 2u + 0u] = abi::cpu_to_le64(e0);
        _page.cpu[ctx * 2u + 1u] = abi::cpu_to_le64(e1);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        return true;
    }

    bool clear_context(uint32_t ctx) {
        return set_context(ctx, 0u, 0u);
    }

    bool get_context(uint32_t ctx, uint64_t& out_ttbr0_pa, uint64_t& out_ttbr1_pa) const {
        if (!valid() || ctx >= kMaxContexts) return false;
        const uint64_t e0 = abi::le64_to_cpu(_page.cpu[ctx * 2u + 0u]);
        const uint64_t e1 = abi::le64_to_cpu(_page.cpu[ctx * 2u + 1u]);
        out_ttbr0_pa = (e0 & kTtbrValid) ? (e0 & kTtbrAddrMask) : 0u;
        out_ttbr1_pa = (e1 & kTtbrValid) ? (e1 & kTtbrAddrMask) : 0u;
        return true;
    }

    void program_hw(uintptr_t uat_mmio_va) const {
        if (!valid() || !uat_mmio_va) return;
        detail::mmio_w32(uat_mmio_va + kRegUatTtbBaseLo, static_cast<uint32_t>(_page.pa & 0xFFFFFFFFu));
        detail::mmio_w32(uat_mmio_va + kRegUatTtbBaseHi, static_cast<uint32_t>(_page.pa >> 32));
        detail::mmio_w32(uat_mmio_va + kRegUatMmuConfig,
                         kUatMmuEnable | kUatMmuGranule16K | kUatMmuTtbr1Enable);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }

private:
    TablePage _page{};
};

} // namespace fb::apple_agx::uat
