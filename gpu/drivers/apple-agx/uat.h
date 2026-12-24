// Apple AGX UAT: GPU page tables, the TTB slot table and the handoff region shared with the firmware
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Formats from Asahi Linux drm/asahi pgtable.rs:30-170 and mmu.rs:113-200, 905-1015 (documentation only).

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace fb::apple_agx::uat {

constexpr uint32_t kPageBits = 14;
constexpr uint64_t kPage = 1ull << kPageBits;
constexpr uint64_t kPageMask = kPage - 1;
constexpr uint32_t kLevels = 3, kLevelBits = 11; // 2048 entries of 8 bytes per 16 KiB table
constexpr uint32_t kEntries = 1u << kLevelBits;
constexpr uint32_t kIas = 39; // per half: TTB0 below 2^39, TTB1 its sign-extended top
constexpr uint64_t kIasMask = (1ull << kIas) - 1;

constexpr uint64_t kPteValid = 3; // table and leaf alike (pgtable.rs:57)
constexpr uint64_t kPteNonGlobal = 1ull << 11, kPteAf = 1ull << 10;
constexpr uint32_t kApShift = 6, kMemattrShift = 2, kHighShift = 52;
constexpr uint64_t kProtBits = (3ull << kApShift) | (7ull << kMemattrShift) | (0xFFFull << kHighShift);

constexpr uint32_t kNumCtx = 64; // TTB slots; 0 is the firmware's own (mmu.rs:116)
constexpr uint64_t kTtbValid = 1, kTtbAsidShift = 48;
constexpr uint64_t kPplMagic = 0x4b1d000000000002ull;

// Access of firmware and GPU, memory attribute (pgtable.rs:72-130)
struct Prot {
    uint8_t ap = 0, memattr = 0;
    uint16_t high = 0;
    constexpr uint64_t pte() const {
        return (uint64_t{ap} << kApShift) | (uint64_t{high} << kHighShift) | (uint64_t{memattr} << kMemattrShift) |
               kPteAf;
    }
};
namespace detail {
constexpr uint8_t kCached = 0, kDev = 1, kUncached = 2;
constexpr uint8_t kApFwGpu = 0, kApFw = 1, kApGpu = 2;
constexpr uint16_t kPxn = 1u << 1, kUxn = 1u << 2, kGpuAccess = 1u << 3;
constexpr Prot prot(uint8_t ap, uint16_t uxn, uint16_t pxn, uint8_t memattr) {
    return {ap, memattr, static_cast<uint16_t>(kGpuAccess | (pxn ? kPxn : 0) | (uxn ? kUxn : 0))};
}
} // namespace detail
inline constexpr Prot kFwMmioRw = detail::prot(detail::kApFw, 1, 0, detail::kDev);
inline constexpr Prot kFwMmioRo = detail::prot(detail::kApFw, 0, 0, detail::kDev);
inline constexpr Prot kFwSharedRw = detail::prot(detail::kApFw, 1, 0, detail::kUncached);
inline constexpr Prot kFwSharedRo = detail::prot(detail::kApFw, 0, 0, detail::kUncached);
inline constexpr Prot kFwPrivRw = detail::prot(detail::kApFw, 1, 0, detail::kCached);
inline constexpr Prot kGpuFwSharedRw = detail::prot(detail::kApFwGpu, 1, 1, detail::kUncached);
inline constexpr Prot kGpuFwPrivRw = detail::prot(detail::kApFwGpu, 1, 1, detail::kCached);
inline constexpr Prot kGpuRoFwPrivRw = detail::prot(detail::kApFw, 1, 1, detail::kCached);
inline constexpr Prot kGpuSharedRw = detail::prot(detail::kApGpu, 1, 0, detail::kUncached);
inline constexpr Prot kGpuSharedRo = detail::prot(detail::kApGpu, 0, 0, detail::kUncached);
inline constexpr Prot kGpuSharedWo = detail::prot(detail::kApGpu, 0, 1, detail::kUncached);

constexpr uint64_t ttb_slot_value(uint64_t ttb, uint32_t asid) {
    return ttb ? ttb | kTtbValid | (uint64_t{asid} << kTtbAsidShift) : 0;
}

// Physical 16 KiB table pages with a CPU view
struct TableOps {
    void* ctx = nullptr;
    uint64_t* (*cpu)(void* ctx, uint64_t pa) = nullptr;
    bool (*alloc)(void* ctx, uint64_t& pa) = nullptr; // zeroed
    void (*free)(void* ctx, uint64_t pa) = nullptr;
};

// One translation table: a user VM (owned root, non-global leaves) or a half of the firmware's own VM
class PageTable {
public:
    PageTable() = default;
    PageTable(const PageTable&) = delete;
    PageTable& operator=(const PageTable&) = delete;
    ~PageTable() { release(); }

    // root 0: allocates one; oas_bits: output address size of the chip (hw/*.rs uat_oas)
    bool init(const TableOps& ops, uint64_t root, bool non_global, uint32_t oas_bits) {
        release();
        ops_ = ops;
        if (!ops_.cpu || (root & kPageMask) || oas_bits < 32 || oas_bits > 48) return false;
        owned_ = root == 0;
        if (owned_ && (!ops_.alloc || !ops_.alloc(ops_.ctx, root))) return false;
        root_ = root, ng_ = non_global, oas_mask_ = (1ull << oas_bits) - 1;
        if (!ops_.cpu(ops_.ctx, root)) return release(), false;
        return true;
    }
    uint64_t ttb() const { return root_; }
    bool ready() const { return root_ != 0; }

    // Maps [va, va + bytes) to the contiguous physical range at pa
    bool map(uint64_t va, uint64_t pa, uint64_t bytes, Prot p) {
        if (((va | pa | bytes) & kPageMask) || !bytes) return false;
        for (uint64_t at = 0; at < bytes; at += kPage)
            if (!set(va + at, pa + at, p)) return unmap(va, at), false;
        return true;
    }
    // Maps count 16 KiB pages at their physical addresses one after another from va
    bool map_pages(uint64_t va, const uint64_t* pages, size_t count, Prot p) {
        if ((va & kPageMask) || !pages) return false;
        for (size_t i = 0; i < count; ++i)
            if ((pages[i] & kPageMask) || !set(va + i * kPage, pages[i], p)) return unmap(va, i * kPage), false;
        return true;
    }
    void unmap(uint64_t va, uint64_t bytes) {
        for (uint64_t at = 0; at < bytes; at += kPage)
            if (volatile uint64_t* e = leaf(va + at, false)) *e = 0;
    }
    // Leaf of va: its physical address and entry
    bool translate(uint64_t va, uint64_t& pa, uint64_t* pte = nullptr) const {
        volatile uint64_t* e = const_cast<PageTable*>(this)->leaf(va, false);
        if (!e || (*e & kPteValid) != kPteValid) return false;
        pa = (*e & oas_mask_ & ~kPageMask) | (va & kPageMask);
        if (pte) *pte = *e;
        return true;
    }
    // Frees the tables of a root init allocated; a given root (the bootloader's) keeps its tables
    void release() {
        if (root_ && owned_ && ops_.free) {
            free_level(root_, kLevels - 1);
            ops_.free(ops_.ctx, root_);
        }
        root_ = 0, owned_ = false;
    }

private:
    static uint32_t index(uint64_t va, uint32_t level) {
        return static_cast<uint32_t>(((va & kIasMask) >> (kPageBits + level * kLevelBits)) & (kEntries - 1));
    }
    volatile uint64_t* leaf(uint64_t va, bool alloc) {
        if (!root_) return nullptr;
        uint64_t table = root_;
        for (uint32_t level = kLevels - 1; level > 0; --level) {
            volatile uint64_t* t = ops_.cpu(ops_.ctx, table);
            if (!t) return nullptr;
            volatile uint64_t& e = t[index(va, level)];
            uint64_t v = e;
            if ((v & kPteValid) != kPteValid) {
                if (!alloc || !ops_.alloc) return nullptr;
                uint64_t pa = 0;
                if (!ops_.alloc(ops_.ctx, pa) || (pa & kPageMask) || !ops_.cpu(ops_.ctx, pa)) return nullptr;
                v = pa | kPteValid;
                __atomic_thread_fence(__ATOMIC_RELEASE);
                e = v;
            }
            table = v & oas_mask_ & ~kPageMask;
        }
        volatile uint64_t* t = ops_.cpu(ops_.ctx, table);
        return t ? &t[index(va, 0)] : nullptr;
    }
    bool set(uint64_t va, uint64_t pa, Prot p) {
        volatile uint64_t* e = leaf(va, true);
        if (!e) return false;
        *e = (pa & oas_mask_) | p.pte() | kPteValid | (ng_ ? kPteNonGlobal : 0);
        return true;
    }
    void free_level(uint64_t table, uint32_t level) {
        if (level == 0) return;
        volatile uint64_t* t = ops_.cpu(ops_.ctx, table);
        if (!t) return;
        for (uint32_t i = 0; i < kEntries; ++i) {
            const uint64_t v = t[i];
            if ((v & kPteValid) != kPteValid) continue;
            const uint64_t next = v & oas_mask_ & ~kPageMask;
            free_level(next, level - 1);
            t[i] = 0;
            ops_.free(ops_.ctx, next);
        }
    }

    TableOps ops_{};
    uint64_t root_ = 0, oas_mask_ = 0;
    bool owned_ = false, ng_ = false;
};

// The handoff region: a two-party lock and per-slot flush requests (mmu.rs:168-183)
namespace handoff {
constexpr uint32_t kMagicAp = 0, kMagicFw = 8, kLockAp = 16, kLockFw = 17, kTurn = 20, kCurSlot = 24, kFlush = 32;
constexpr uint32_t kFlushBytes = 24; // state, addr, size
constexpr uint32_t kUnk2 = kFlush + (kNumCtx + 1) * kFlushBytes, kUnk3 = kUnk2 + 8;
constexpr uint32_t kBytes = kUnk3 + 8;
static_assert(kUnk2 == 1592 && kBytes == 1608);
} // namespace handoff

class Handoff {
public:
    explicit Handoff(uint8_t* cpu = nullptr) : p_(cpu) {}
    bool ok() const { return p_ != nullptr; }

    // Peterson lock against the firmware (mmu.rs:913-931)
    void lock() {
        st8(handoff::kLockAp, 1);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        while (ld8(handoff::kLockFw)) {
            if (ld32(handoff::kTurn)) {
                st8(handoff::kLockAp, 0);
                while (ld32(handoff::kTurn)) {}
                st8(handoff::kLockAp, 1);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
            }
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
    }
    void unlock() {
        st32(handoff::kTurn, 1);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        st8(handoff::kLockAp, 0);
    }
    // Announces the driver; true once the firmware answered within tries calls of poll()
    template <class Poll> bool init(uint32_t tries, Poll&& poll) {
        st64(handoff::kMagicAp, kPplMagic);
        st32(handoff::kCurSlot, 0);
        st64(handoff::kUnk3, 0);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        bool up = false;
        for (uint32_t i = 0; i <= tries && !up; ++i) {
            lock();
            up = ld64(handoff::kMagicFw) == kPplMagic;
            unlock();
            if (!up && i < tries) poll();
        }
        if (!up) return false;
        for (uint32_t s = 0; s <= kNumCtx; ++s)
            for (uint32_t w = 0; w < 3; ++w) st64(handoff::kFlush + s * handoff::kFlushBytes + w * 8, 0);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        return true;
    }
    // Slot the firmware is running, -1 for none
    int32_t current_slot() const {
        const uint32_t s = ld32(handoff::kCurSlot);
        return s == 0 || s == 0xFFFFFFFFu ? -1 : static_cast<int32_t>(s);
    }
    // Flush request of slot (kNumCtx: the firmware VM): state 1 asks, the firmware answers 2 (mmu.rs:983-1015)
    void begin_flush(uint32_t slot, uint64_t va, uint64_t bytes) {
        const uint32_t f = handoff::kFlush + slot * handoff::kFlushBytes;
        st64(f + 8, va);
        st64(f + 16, bytes);
        __atomic_thread_fence(__ATOMIC_RELEASE);
        st64(f, 1);
    }
    uint64_t flush_state(uint32_t slot) const { return ld64(handoff::kFlush + slot * handoff::kFlushBytes); }
    void end_flush(uint32_t slot) { st64(handoff::kFlush + slot * handoff::kFlushBytes, 0); }

private:
    uint8_t ld8(uint32_t o) const { return *reinterpret_cast<volatile const uint8_t*>(p_ + o); }
    uint32_t ld32(uint32_t o) const { return *reinterpret_cast<volatile const uint32_t*>(p_ + o); }
    uint64_t ld64(uint32_t o) const { return *reinterpret_cast<volatile const uint64_t*>(p_ + o); }
    void st8(uint32_t o, uint8_t v) { *reinterpret_cast<volatile uint8_t*>(p_ + o) = v; }
    void st32(uint32_t o, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(p_ + o) = v; }
    void st64(uint32_t o, uint64_t v) { *reinterpret_cast<volatile uint64_t*>(p_ + o) = v; }

    uint8_t* p_;
};

// TTB slot table: per slot ttb0 and ttb1 (mmu.rs:188-194); write it with the handoff locked
inline void write_slot(uint8_t* ttbs, uint32_t slot, uint64_t ttb0, uint64_t ttb1) {
    auto* s = reinterpret_cast<volatile uint64_t*>(ttbs + slot * 16u);
    s[0] = ttb0;
    s[1] = ttb1;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
inline uint64_t read_slot(const uint8_t* ttbs, uint32_t slot, uint32_t half) {
    return reinterpret_cast<volatile const uint64_t*>(ttbs + slot * 16u)[half];
}
constexpr uint64_t kTtbsBytes = kNumCtx * 16u;

} // namespace fb::apple_agx::uat
