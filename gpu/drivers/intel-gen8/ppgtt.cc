// Intel Gen8 to Gen11 per-process GTT: tables created on demand below a PML4, scratch tables for the rest
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "ppgtt.h"
#include "abi/endian.h"
#include "core/mem.h"

namespace fb::gen8 {

void Ppgtt::put(Node& n, uint32_t i, uint64_t v) {
    *reinterpret_cast<volatile uint64_t*>(n.page.cpu + i * 8) = abi::cpu_to_le64(v);
    if (src_.flush) src_.flush(src_.ctx, n.page.cpu + i * 8, 8);
}

uint64_t Ppgtt::get(const Node& n, uint32_t i) const {
    return abi::le64_to_cpu(*reinterpret_cast<const volatile uint64_t*>(n.page.cpu + i * 8));
}

Ppgtt::Node* Ppgtt::table(uint32_t level) {
    auto* n = gpu::make<Node>();
    if (!n) return nullptr;
    if (!src_.get(src_.ctx, n->page) || (level && !n->sub.resize(kPtEntries))) return gpu::destroy(n), nullptr;
    for (uint32_t i = 0; i < kPtEntries; ++i) {
        *reinterpret_cast<volatile uint64_t*>(n->page.cpu + i * 8) = abi::cpu_to_le64(scratch_[level]);
        if (level) n->sub[i] = nullptr;
    }
    if (src_.flush) src_.flush(src_.ctx, n->page.cpu, kPtEntries * 8);
    ++pages_;
    return n;
}

// Scratch tables of the levels below the root: each points to the one beneath, the lowest to the scratch page.
bool Ppgtt::init(const PtSource& src, uint64_t pte_scratch, uint64_t pde_flags) {
    src_ = src, pde_flags_ = pde_flags;
    scratch_[0] = pte_scratch;
    for (uint32_t level = 1; level < kPtLevels; ++level) {
        Node* s = table(level - 1);
        if (!s) return false;
        scratch_[level] = (s->page.bus & kPteAddr) | pde_flags;
    }
    return (root_ = table(kPtLevels - 1)) != nullptr;
}

uint64_t Ppgtt::root_bus() const { return root_ ? root_->page.bus : 0; }

bool Ppgtt::map(uint64_t va, uint64_t pte) {
    if (!root_ || va >= kPpgttBytes) return false;
    Node* n = root_;
    for (uint32_t level = kPtLevels - 1; level; --level) {
        const uint32_t i = index(va, level);
        if (!n->sub[i]) {
            Node* t = table(level - 1);
            if (!t) return false;
            n->sub[i] = t;
            put(*n, i, (t->page.bus & kPteAddr) | pde_flags_);
        }
        n = n->sub[i];
    }
    put(*n, index(va, 0), pte);
    return true;
}

void Ppgtt::unmap(uint64_t va) {
    Node* n = root_;
    for (uint32_t level = kPtLevels - 1; n && level; --level) n = n->sub[index(va, level)];
    if (n) put(*n, index(va, 0), scratch_[0]);
}

uint64_t Ppgtt::lookup(uint64_t va) const {
    const Node* n = root_;
    for (uint32_t level = kPtLevels - 1; n && level; --level) {
        const Node* next = n->sub[index(va, level)];
        if (!next) return scratch_[0];
        n = next;
    }
    return n ? get(*n, index(va, 0)) : 0;
}

} // namespace fb::gen8
