// Adreno 7xx: the memory of gpu-srv in a GPU address space
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/qcom-adreno/mem.h"

namespace fb::adreno::mem {

namespace {
constexpr uint64_t kPage = mmu::kPage;
constexpr uint64_t page_up(uint64_t v) { return (v + kPage - 1) & ~(kPage - 1); }
} // namespace

uint32_t Space::flags(bool exec) const {
    return mmu::kRead | mmu::kWrite | (exec ? 0u : uint32_t(mmu::kNoExec)) |
           (p_->dma_coherent ? uint32_t(mmu::kCached) : 0u);
}

bool Space::init(const Platform& p, mmu::PageTable& pt, uint32_t asid, uint64_t vram_pa, uint64_t vram_bytes,
                 uint64_t reach) {
    release();
    vram_bytes &= ~(kPage - 1);
    reach &= ~(kPage - 1);
    if (vram_pa % kPage || kBase + vram_bytes + kPage + reach > (1ull << pt.va_bits())) return false;
    p_ = &p, pt_ = &pt, asid_ = asid;
    // The display memory is write-combined for the CPU: the GPU does not snoop it
    if (vram_bytes && !pt.map(kBase, vram_pa, vram_bytes, mmu::kRead | mmu::kWrite | mmu::kNoExec)) return p_ = nullptr, false;
    vram_ = vram_bytes;
    // A guard page keeps offset vram_ itself unused, so that the heap never hands out 0
    if (reach && !heap_.init(vram_ + kPage, reach)) return release(), false;
    reach_ = reach;
    return true;
}

void Space::release() {
    if (!p_) return;
    while (maps_.size()) {
        const Map& m = maps_[maps_.size() - 1];
        pt_->unmap(kBase + m.off, m.size);
        if (m.buf.cpu && p_->dma_free) {
            DmaBuf b = m.buf;
            p_->dma_free(p_->ctx, b);
        }
        maps_.pop();
    }
    if (vram_) pt_->unmap(kBase, vram_);
    if (p_->smmu_tlb_flush) p_->smmu_tlb_flush(p_->ctx, SmmuContext::kGpu, asid_);
    heap_.reset();
    p_ = nullptr, pt_ = nullptr, vram_ = reach_ = 0;
}

size_t Space::above(uint64_t off) const {
    size_t lo = 0, hi = maps_.size();
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (maps_[mid].off <= off) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

const Space::Map* Space::at(uint64_t off) const {
    const size_t i = above(off);
    return i && off - maps_[i - 1].off < maps_[i - 1].size ? &maps_[i - 1] : nullptr;
}

bool Space::add(const Map& m) {
    const size_t to = above(m.off);
    size_t i = maps_.size();
    if (!maps_.push({})) return false;
    for (; i > to; --i) maps_[i] = maps_[i - 1];
    maps_[i] = m;
    return true;
}

void Space::drop(size_t i) {
    for (; i + 1 < maps_.size(); ++i) maps_[i] = maps_[i + 1];
    maps_.pop();
}

bool Space::take(uint64_t bytes, uint64_t& off, uint8_t*& cpu, uint64_t& size, bool exec) {
    if (!p_ || !bytes || !p_->dma_alloc || bytes > reach_) return false;
    const uint64_t sz = page_up(bytes);
    // 2 MiB alignment lets large buffers use block mappings
    const uint64_t o = heap_.alloc(sz, sz >= mmu::kBlock2M ? mmu::kBlock2M : kPage);
    if (!o) return false;
    Map m{o, sz, nullptr, {}};
    if (!p_->dma_alloc(p_->ctx, sz, m.buf) || !m.buf.cpu) return heap_.release(o, sz), false;
    if (!pt_->map(kBase + o, m.buf.pa, sz, flags(exec)) || !add({o, sz, m.buf.cpu, m.buf})) {
        pt_->unmap(kBase + o, sz);
        p_->dma_free(p_->ctx, m.buf);
        heap_.release(o, sz);
        return false;
    }
    off = o, cpu = m.buf.cpu, size = sz;
    return true;
}

uint64_t Space::give(uint64_t off) {
    const Map* m = p_ ? at(off) : nullptr;
    if (!m || m->off != off || !m->buf.cpu) return 0;
    const size_t i = static_cast<size_t>(m - &maps_[0]);
    Map g = maps_[i];
    drop(i);
    pt_->unmap(kBase + g.off, g.size);
    if (p_->smmu_tlb_flush) p_->smmu_tlb_flush(p_->ctx, SmmuContext::kGpu, asid_);
    p_->dma_free(p_->ctx, g.buf);
    heap_.release(g.off, g.size);
    return g.size;
}

bool Space::map(const uint64_t* bus, uint32_t count, uint32_t page, uint8_t* cpu, uint64_t& off) {
    if (!p_ || !can_share() || !bus || !count || !page || page % kPage) return false;
    const uint64_t sz = uint64_t(count) * page;
    if (sz > reach_) return false;
    const uint64_t o = heap_.alloc(sz, kPage);
    if (!o) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (bus[i] % kPage || !pt_->map(kBase + o + uint64_t(i) * page, bus[i], page, flags())) {
            pt_->unmap(kBase + o, uint64_t(i) * page);
            heap_.release(o, sz);
            return false;
        }
    if (!add({o, sz, cpu, {}})) {
        pt_->unmap(kBase + o, sz);
        heap_.release(o, sz);
        return false;
    }
    off = o;
    return true;
}

void Space::unmap(uint64_t off) {
    const Map* m = p_ ? at(off) : nullptr;
    if (!m || m->off != off || m->buf.cpu) return;
    const size_t i = static_cast<size_t>(m - &maps_[0]);
    const Map g = maps_[i];
    drop(i);
    pt_->unmap(kBase + g.off, g.size);
    if (p_->smmu_tlb_flush) p_->smmu_tlb_flush(p_->ctx, SmmuContext::kGpu, asid_);
    heap_.release(g.off, g.size);
}

uint8_t* Space::cpu(uint64_t off, uint64_t bytes) const {
    const Map* m = p_ ? at(off) : nullptr;
    if (!m || !m->cpu || bytes > m->size - (off - m->off)) return nullptr;
    return m->cpu + (off - m->off);
}

} // namespace fb::adreno::mem
