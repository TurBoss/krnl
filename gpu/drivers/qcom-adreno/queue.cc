// Adreno 7xx command queue of gpu-srv: recorded packets, scratch memory and fence tokens
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/qcom-adreno/queue.h"

namespace fb::adreno {

bool Queue::init(Gpu& g, const Context& c, bool coherent) {
    release();
    gpu_ = &g, ctx_ = &c;
    flags_ = mmu::kRead | mmu::kWrite | (coherent ? uint32_t(mmu::kCached) : 0u);
    cur_ = 0;
    return true;
}

void Queue::release() {
    if (gpu_)
        for (size_t i = 0; i < chunks_.size(); ++i) gpu_->free_global(chunks_[i].buf);
    chunks_.clear();
    words_.clear(), prologue_.clear();
    w_.ok = true;
    gpu_ = nullptr, ctx_ = nullptr, cur_ = 0, last_ = 0, last_seq_ = 0;
}

uint64_t Queue::retired() const {
    if (!gpu_) return last_;
    return last_ - static_cast<uint32_t>(last_seq_ - gpu_->retired());
}

bool Queue::passed(uint64_t token) const { return token <= retired(); }

bool Queue::scratch(uint64_t bytes, uint32_t align, uint64_t& iova, uint8_t*& cpu) {
    if (!gpu_ || !bytes || !align || align & (align - 1) || align > mmu::kPage) return false;
    auto fits = [&](const Chunk& c) { return ((c.used + align - 1) & ~uint64_t(align - 1)) + bytes <= c.buf.bytes; };
    if (cur_ >= chunks_.size() || !fits(chunks_[cur_])) {
        // A chunk the GPU is done with, else a new one
        const uint64_t done = retired();
        size_t i = 0;
        for (; i < chunks_.size(); ++i)
            if (chunks_[i].token <= done && chunks_[i].buf.bytes >= bytes) break;
        if (i == chunks_.size()) {
            Chunk c;
            if (!gpu_->alloc_global(c.buf, bytes > kChunkBytes ? bytes : kChunkBytes, flags_)) return false;
            if (!chunks_.push(c)) return gpu_->free_global(c.buf), false;
        }
        chunks_[i].used = 0, cur_ = i;
    }
    Chunk& c = chunks_[cur_];
    const uint64_t off = (c.used + align - 1) & ~uint64_t(align - 1);
    c.used = off + bytes;
    c.token = last_ + 1;
    iova = c.buf.iova + off, cpu = c.buf.mem.cpu + off;
    return true;
}

bool Queue::flush() {
    if (empty()) return true;
    const uint32_t pro = static_cast<uint32_t>(prologue_.size()), n = pro + static_cast<uint32_t>(words_.size());
    uint64_t iova = 0;
    uint8_t* cpu = nullptr;
    bool ok = w_.ok && gpu_ && scratch(uint64_t(n) * 4, 32, iova, cpu);
    uint32_t seq = 0;
    if (ok) {
        if (pro) __builtin_memcpy(cpu, prologue_.data(), size_t(pro) * 4);
        __builtin_memcpy(cpu + size_t(pro) * 4, words_.data(), words_.size() * 4);
        const Ib ib{iova, n};
        ok = gpu_->submit(*ctx_, &ib, 1, seq);
    }
    words_.clear();
    w_.ok = true;
    if (!ok) return false;
    last_ += static_cast<uint32_t>(seq - last_seq_);
    last_seq_ = seq;
    return true;
}

uint64_t Queue::fence() {
    (void)flush();
    return last_;
}

bool Queue::wait_idle(uint32_t timeout_us) {
    (void)flush();
    return !last_ || (gpu_ && gpu_->wait(last_seq_, timeout_us));
}

} // namespace fb::adreno
