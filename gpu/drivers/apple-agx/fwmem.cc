// Apple AGX memory: table pages and VM heaps
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/fwmem.h"

#include "common/mem.h"

namespace fb::apple_agx {

namespace {
template <class T> bool insert_at(gpu::Vec<T>& v, size_t at, const T& x) {
    if (!v.push(x)) return false;
    for (size_t i = v.size() - 1; i > at; --i) v[i] = v[i - 1];
    v[at] = x;
    return true;
}
} // namespace

void TablePool::release() {
    for (DmaBuf* b : bufs_) {
        if (p_ && p_->dma_free) p_->dma_free(p_->ctx, *b);
        usr::destroy(b);
    }
    bufs_.clear();
    pages_.clear();
    used_ = 0;
}

bool TablePool::adopt(uint64_t pa, uint8_t* cpu) {
    if ((pa & uat::kPageMask) || !cpu) return false;
    size_t i = 0;
    while (i < pages_.size() && pages_[i].pa < pa) ++i;
    if (i < pages_.size() && pages_[i].pa == pa) return pages_[i].cpu == cpu;
    return insert_at(pages_, i, Page{pa, cpu, false, false});
}

uint64_t* TablePool::cpu_of(void* ctx, uint64_t pa) {
    auto* self = static_cast<TablePool*>(ctx);
    size_t lo = 0, hi = self->pages_.size();
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (self->pages_[mid].pa < pa) lo = mid + 1;
        else hi = mid;
    }
    if (lo == self->pages_.size() || self->pages_[lo].pa != pa || self->pages_[lo].free) return nullptr;
    return reinterpret_cast<uint64_t*>(self->pages_[lo].cpu);
}

bool TablePool::alloc_of(void* ctx, uint64_t& pa) {
    auto* self = static_cast<TablePool*>(ctx);
    for (Page& pg : self->pages_)
        if (pg.free) {
            for (uint64_t i = 0; i < uat::kPage / 8; ++i) reinterpret_cast<volatile uint64_t*>(pg.cpu)[i] = 0;
            pg.free = false;
            pa = pg.pa;
            ++self->used_;
            return true;
        }
    if (!self->p_ || !self->p_->dma_alloc) return false;
    // Table walks by the UAT see writes through a write-combined mapping
    constexpr uint32_t kBatch = 16;
    auto* b = usr::make<DmaBuf>();
    if (!b) return false;
    if (!self->p_->dma_alloc(self->p_->ctx, kBatch * uat::kPage, true, *b) || b->pages.size() != kBatch) {
        if (b->cpu && self->p_->dma_free) self->p_->dma_free(self->p_->ctx, *b);
        usr::destroy(b);
        return false;
    }
    if (!self->bufs_.push(b)) {
        self->p_->dma_free(self->p_->ctx, *b);
        usr::destroy(b);
        return false;
    }
    for (uint32_t i = 0; i < kBatch; ++i) {
        const uint64_t ppa = b->pages[i];
        size_t at = 0;
        while (at < self->pages_.size() && self->pages_[at].pa < ppa) ++at;
        if (!insert_at(self->pages_, at, Page{ppa, b->cpu + i * uat::kPage, true, true})) return false;
    }
    return alloc_of(ctx, pa);
}

void TablePool::free_of(void* ctx, uint64_t pa) {
    auto* self = static_cast<TablePool*>(ctx);
    for (Page& pg : self->pages_)
        if (pg.pa == pa && !pg.free && pg.owned) {
            pg.free = true;
            --self->used_;
            return;
        }
}

bool Heap::init(const Platform& p, uat::PageTable& pt, uint32_t asid, uint64_t base, uint64_t top, uat::Prot prot,
                bool wc, uint64_t arena) {
    release();
    if ((base | top) & uat::kPageMask || !base || top <= base || !arena) return false;
    p_ = &p, pt_ = &pt, asid_ = asid, base_ = base, top_ = top, prot_ = prot, wc_ = wc;
    arena_ = (arena + uat::kPageMask) & ~uat::kPageMask;
    return va_.init(base, top - base);
}

void Heap::release() {
    for (Arena* a : arenas_) {
        if (pt_) pt_->unmap(a->va, a->bytes);
        if (p_ && p_->tlbi) p_->tlbi(p_->ctx, asid_, a->va, a->bytes);
        if (p_ && p_->dma_free) p_->dma_free(p_->ctx, *a->buf);
        usr::destroy(a->buf);
        a->free.reset();
        usr::destroy(a);
    }
    arenas_.clear();
    va_.reset();
    mapped_ = 0;
}

bool Heap::grow(uint64_t bytes, uint32_t align) {
    const uint64_t size = bytes > arena_ ? (bytes + uat::kPageMask) & ~uat::kPageMask : arena_;
    const uint64_t va = va_.alloc(size, align > uat::kPage ? align : uat::kPage);
    if (!va) return false;
    auto* a = usr::make<Arena>();
    auto* b = a ? usr::make<DmaBuf>() : nullptr;
    if (!b) {
        usr::destroy(a);
        va_.release(va, size);
        return false;
    }
    a->va = va, a->bytes = size, a->buf = b;
    const bool ok = p_->dma_alloc(p_->ctx, size, wc_, *b) && b->pages.size() == size / uat::kPage &&
                    pt_->map_pages(va, b->pages.data(), b->pages.size(), prot_) && a->free.init(va, size) &&
                    arenas_.push(a);
    if (!ok) {
        pt_->unmap(va, size);
        if (b->cpu) p_->dma_free(p_->ctx, *b);
        usr::destroy(b);
        a->free.reset();
        usr::destroy(a);
        va_.release(va, size);
        return false;
    }
    mapped_ += size;
    return true;
}

bool Heap::alloc(uint64_t bytes, uint32_t align, uint8_t*& cpu, uint64_t& va) {
    if (!pt_ || !bytes || !align || (align & (align - 1)) || align > kMaxAlign) return false;
    if (align < 256) align = 256;
    bytes = (bytes + 255) & ~uint64_t{255};
    for (int pass = 0; pass < 2; ++pass) {
        for (Arena* a : arenas_) {
            const uint64_t at = a->free.alloc(bytes, align);
            if (!at) continue;
            va = at;
            cpu = a->buf->cpu + (at - a->va);
            __builtin_memset(cpu, 0, bytes);
            return true;
        }
        if (pass == 0 && !grow(bytes, align)) return false;
    }
    return false;
}

void Heap::free(uint64_t va, uint64_t bytes) {
    bytes = (bytes + 255) & ~uint64_t{255};
    for (Arena* a : arenas_)
        if (va >= a->va && va + bytes <= a->va + a->bytes) return a->free.release(va, bytes);
}

bool Heap::va_of(const uint8_t* cpu, uint64_t& va) const {
    for (const Arena* a : arenas_)
        if (cpu >= a->buf->cpu && cpu < a->buf->cpu + a->bytes) return va = a->va + (cpu - a->buf->cpu), true;
    return false;
}

const Heap::Arena* Heap::arena_of(uint64_t va) const {
    for (const Arena* a : arenas_)
        if (va >= a->va && va < a->va + a->bytes) return a;
    return nullptr;
}

uint8_t* Heap::cpu(uint64_t va, uint64_t bytes) const {
    const Arena* a = arena_of(va);
    if (!a || va + bytes > a->va + a->bytes) return nullptr;
    return a->buf->cpu + (va - a->va);
}

} // namespace fb::apple_agx
