// Broadcom V3D per-job memory: control lists, shader records and uniforms, returned once the job passed
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/arena.h"

namespace fb::v3d {

bool Arena::alloc(Device& d, uint32_t bytes, uint32_t align, uint8_t*& cpu, uint32_t& gpu) {
    if (!bytes || !align || (align & (align - 1)) || align > pte::kPage) return false;
    if (!live_.empty()) {
        const Bo& b = live_.back();
        const uint32_t at = (used_ + align - 1) & ~(align - 1);
        if (at <= b.bytes && b.bytes - at >= bytes) {
            cpu = b.cpu + at, gpu = b.gpu + at, used_ = at + bytes;
            return true;
        }
    }
    Bo bo;
    if (bytes <= kChunk && !spare_.empty()) {
        bo = spare_.back();
        spare_.resize(spare_.size() - 1);
    } else if (!bo_alloc(d, bytes > kChunk ? bytes : kChunk, bo)) {
        return false;
    }
    if (!live_.push(bo)) return bo_free(d, bo), false;
    cpu = bo.cpu, gpu = bo.gpu, used_ = bytes;
    return true;
}

void Arena::retire(uint64_t seq) {
    uint32_t kept = 0;
    for (uint32_t i = 0; i < live_.size(); ++i)
        if (!held_.push({live_[i], seq})) live_[kept++] = live_[i]; // a later job takes it over, which passes later
    live_.resize(kept);
    used_ = kept ? live_.back().bytes : 0;
}

void Arena::reclaim(Device& d, const Queue& q, uint32_t keep) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < held_.size(); ++i) {
        if (!passed(q, held_[i].seq)) {
            held_[n++] = held_[i];
            continue;
        }
        Bo bo = held_[i].bo;
        if (bo.bytes != kChunk || spare_.size() >= keep || !spare_.push(bo)) bo_free(d, bo);
    }
    held_.resize(n);
}

void Arena::release(Device& d) {
    for (uint32_t i = 0; i < live_.size(); ++i) bo_free(d, live_[i]);
    for (uint32_t i = 0; i < spare_.size(); ++i) bo_free(d, spare_[i]);
    for (uint32_t i = 0; i < held_.size(); ++i) bo_free(d, held_[i].bo);
    live_.clear(), spare_.clear(), held_.clear();
    used_ = 0;
}

bool ClStream::begin(Device& d, Arena& a, uint32_t ver) {
    d_ = &d, a_ = &a, ver_ = ver, ok_ = true;
    w_ = {};
    if (!chunk(64)) return ok_ = false;
    start_ = w_.start();
    return true;
}

bool ClStream::chunk(uint32_t n) {
    constexpr uint32_t kList = 16u * 1024u;
    const uint32_t bytes = n + kBranchBytes > kList ? n + kBranchBytes : kList;
    uint8_t* cpu = nullptr;
    uint32_t gpu = 0;
    if (!a_->alloc(*d_, bytes, 16, cpu, gpu)) return false;
    if (w_.start()) {
        // Every chunk keeps room for the branch behind its packets
        cl::Writer tail(w_.cursor(), w_.here(), kBranchBytes);
        cl::branch(tail, ver_, cl::kBranch, gpu);
    }
    w_ = cl::Writer(cpu, gpu, bytes - kBranchBytes);
    return true;
}

cl::Writer& ClStream::w(uint32_t n) {
    if (ok_ && w_.ok() && w_.left() < n && !chunk(n)) ok_ = false;
    if (!ok_) w_.packet(0, 0); // makes the writer refuse what follows
    return w_;
}

const uint8_t* Arena::cpu_of(uint32_t gpu, uint32_t* avail) const {
    auto in = [&](const Bo& b) -> const uint8_t* {
        if (gpu < b.gpu || gpu - b.gpu >= b.bytes) return nullptr;
        *avail = static_cast<uint32_t>(b.bytes - (gpu - b.gpu));
        return b.cpu + (gpu - b.gpu);
    };
    for (uint32_t i = 0; i < live_.size(); ++i)
        if (const uint8_t* c = in(live_[i])) return c;
    for (uint32_t i = 0; i < held_.size(); ++i)
        if (const uint8_t* c = in(held_[i].bo)) return c;
    return nullptr;
}

} // namespace fb::v3d
