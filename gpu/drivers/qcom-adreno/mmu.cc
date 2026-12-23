// Qualcomm Adreno 7xx GPU and GMU address spaces: AArch64 stage 1 page tables for the adreno SMMU
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/qcom-adreno/mmu.h"

#include "abi/endian.h"

namespace fb::adreno::mmu {
namespace {

#if __SIZEOF_POINTER__ >= 8
uint64_t ld(const uint64_t* e) { return abi::le64_to_cpu(__atomic_load_n(e, __ATOMIC_RELAXED)); }
void st(uint64_t* e, uint64_t v) { __atomic_store_n(e, abi::cpu_to_le64(v), __ATOMIC_RELEASE); }
#else
uint64_t ld(const uint64_t* e) { return abi::le64_to_cpu(*reinterpret_cast<const volatile uint64_t*>(e)); }
void st(uint64_t* e, uint64_t v) {
    __atomic_thread_fence(__ATOMIC_RELEASE);
    *reinterpret_cast<volatile uint64_t*>(e) = abi::cpu_to_le64(v);
}
#endif
bool is_table(uint64_t d, uint32_t level) { return (d & 3u) == 3u && level < 3; }
uint64_t level_bytes(uint32_t level) { return 1ull << (39 - 9 * level); }

} // namespace

uint64_t leaf_bits(uint32_t flags, bool coherent) {
    const bool cached = (flags & kCached) && coherent;
    uint64_t d = kDescAf | (cached ? kDescShInner : kDescShOuter);
    d |= static_cast<uint64_t>(cached ? kAttrCached : kAttrNonCached) << 2;
    if (!(flags & kWrite)) d |= kDescApReadOnly;
    if (!(flags & kPriv)) d |= kDescApUnpriv;
    if (flags & kNoExec) d |= kDescXn | kDescPxn;
    if (!(flags & kGlobal)) d |= kDescNg;
    return d;
}

bool PageTable::init(const Platform& p, uint32_t va_bits) {
    destroy();
    if (va_bits != 48 && va_bits != 39) return false;
    p_ = &p, va_bits_ = va_bits;
    root_pa_ = new_table();
    return root_pa_ != 0;
}

void PageTable::destroy() {
    if (p_ && p_->dma_free)
        for (DmaBuf& b : tables_) p_->dma_free(p_->ctx, b);
    tables_.reset();
    root_pa_ = 0;
}

uint64_t PageTable::new_table() {
    DmaBuf b{};
    if (!p_ || !p_->dma_alloc || !p_->dma_alloc(p_->ctx, kPage, b) || !b.cpu || (b.pa & (kPage - 1))) return 0;
    for (uint32_t i = 0; i < 512; ++i) st(reinterpret_cast<uint64_t*>(b.cpu) + i, 0);
    size_t pos = tables_.size();
    while (pos && tables_[pos - 1].pa > b.pa) --pos;
    if (!tables_.push(b)) {
        p_->dma_free(p_->ctx, b);
        return 0;
    }
    for (size_t i = tables_.size() - 1; i > pos; --i) tables_[i] = tables_[i - 1];
    tables_[pos] = b;
    return b.pa;
}

uint64_t* PageTable::table_cpu(uint64_t pa) const {
    size_t lo = 0, hi = tables_.size();
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (tables_[mid].pa < pa) lo = mid + 1;
        else hi = mid;
    }
    return lo < tables_.size() && tables_[lo].pa == pa ? reinterpret_cast<uint64_t*>(tables_[lo].cpu) : nullptr;
}

uint64_t* PageTable::leaf_slot(uint64_t va, uint32_t leaf_level, bool alloc) {
    uint64_t* t = table_cpu(root_pa_);
    for (uint32_t level = top_level(); t; ++level) {
        uint64_t* e = t + index(va, level);
        if (level == leaf_level) return e;
        const uint64_t d = ld(e);
        if (is_table(d, level)) {
            t = table_cpu(d & kDescAddr);
            continue;
        }
        if (d & kDescValid) {
            if (!alloc) return nullptr;
            // Split a block so that a part of it can change: the new table repeats its pages
            const uint64_t pa = new_table();
            if (!pa) return nullptr;
            uint64_t* nt = table_cpu(pa);
            const uint64_t step = level_bytes(level + 1);
            const uint64_t attrs = d & ~kDescAddr & ~3ull;
            for (uint32_t i = 0; i < 512; ++i)
                st(nt + i, ((d & kDescAddr) + i * step) | attrs | kDescValid | (level + 1 == 3 ? kDescTable : 0));
            st(e, pa | kDescTable | kDescValid);
            t = nt;
            continue;
        }
        if (!alloc) return nullptr;
        const uint64_t pa = new_table();
        if (!pa) return nullptr;
        st(e, pa | kDescTable | kDescValid);
        t = table_cpu(pa);
    }
    return nullptr;
}

bool PageTable::map(uint64_t va, uint64_t pa, uint64_t bytes, uint32_t flags) {
    va &= kVaMask;
    if (!root_pa_ || ((va | pa | bytes) & (kPage - 1)) || !bytes || va + bytes > (1ull << va_bits_)) return false;
    const uint64_t attrs = leaf_bits(flags, p_->dma_coherent);
    for (uint64_t off = 0; off < bytes;) {
        const uint64_t v = va + off, a = pa + off;
        const bool block = !((v | a) & (kBlock2M - 1)) && bytes - off >= kBlock2M;
        uint64_t* e = leaf_slot(v, block ? 2 : 3, true);
        if (!e || (ld(e) & kDescValid)) {
            if (off) unmap(va, off);
            return false;
        }
        st(e, (a & kDescAddr) | attrs | kDescValid | (block ? 0 : kDescTable));
        off += block ? kBlock2M : kPage;
    }
    return true;
}

void PageTable::unmap(uint64_t va, uint64_t bytes) {
    va &= kVaMask;
    for (uint64_t off = 0; off < bytes;) {
        const uint64_t v = va + off;
        // A whole 2 MiB block goes at once, a part of one is split first
        uint64_t* e = leaf_slot(v, 2, false);
        if (e && (ld(e) & 3u) == 1u && !(v & (kBlock2M - 1)) && bytes - off >= kBlock2M) {
            st(e, 0);
            off += kBlock2M;
            continue;
        }
        if (!e || !(ld(e) & kDescValid)) {
            off += kBlock2M - (v & (kBlock2M - 1));
            continue;
        }
        e = leaf_slot(v, 3, e && (ld(e) & 3u) == 1u);
        if (e) st(e, 0);
        off += kPage;
    }
}

uint64_t PageTable::translate(uint64_t va, uint64_t* desc) const {
    va &= kVaMask;
    const uint64_t* t = table_cpu(root_pa_);
    for (uint32_t level = top_level(); t && level <= 3; ++level) {
        const uint64_t d = ld(t + index(va, level));
        if (!(d & kDescValid)) break;
        if (is_table(d, level)) {
            t = table_cpu(d & kDescAddr);
            continue;
        }
        if (level < 2 || (level == 3 && !(d & kDescTable))) break;
        if (desc) *desc = d;
        return (d & kDescAddr & ~(level_bytes(level) - 1)) | (va & (level_bytes(level) - 1));
    }
    return ~0ull;
}

} // namespace fb::adreno::mmu
