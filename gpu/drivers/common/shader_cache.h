// Compiled shaders by the content of their IR: equal ones are shared, and unused ones stay for the next program
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/ir.h"

namespace fb {

class ShaderCache {
public:
    // Base of the driver's shader object
    struct Node {
    private:
        friend class ShaderCache;
        gpu::Vec<uint8_t> wire; // serialized IR, empty: not shared
        uint64_t hash = 0;
        size_t bytes = 0;       // while unused: what it holds
        uint32_t refs = 1;
        Node* next = nullptr;                      // of the same bucket
        Node *older = nullptr, *newer = nullptr;   // unused ones, by the time of the last release
    };

    // An equal shader with a new reference; otherwise null, and wire and hash are for add()
    Node* find(const gpu::shader::Module& ir, gpu::Vec<uint8_t>& wire, uint64_t& hash) {
        if (!gpu::shader::serialize(ir, wire) || wire.failed()) return wire.reset(), nullptr;
        hash = 0xcbf29ce484222325ull;
        for (size_t i = 0; i < wire.size(); ++i) hash = (hash ^ wire[i]) * 0x100000001b3ull;
        for (Node* n = buckets_.empty() ? nullptr : *slot(hash); n; n = n->next) {
            if (n->hash != hash || n->wire.size() != wire.size() || __builtin_memcmp(&n->wire[0], &wire[0], wire.size())) continue;
            if (!n->refs++) unlink(n);
            return n;
        }
        return nullptr;
    }

    // Without memory the shader is only not shared
    void add(Node* n, gpu::Vec<uint8_t>&& wire, uint64_t hash) {
        if (wire.empty() || (count_ >= buckets_.size() && !grow())) return;
        n->wire = static_cast<gpu::Vec<uint8_t>&&>(wire), n->hash = hash;
        Node** s = slot(hash);
        n->next = *s, *s = n, ++count_;
    }

    // Gives a reference back; true: the caller destroys the shader. bytes: memory of its programs
    bool release(Node* n, size_t bytes) {
        if (--n->refs) return false;
        if (n->wire.empty()) return true;
        n->bytes = bytes + n->wire.size(), unused_ += n->bytes;
        n->older = newest_, n->newer = nullptr;
        (newest_ ? newest_->newer : oldest_) = n, newest_ = n;
        return false;
    }

    size_t unused() const { return unused_; }
    size_t size() const { return count_; }

    // Takes out the shader that is unused for the longest time, for the caller to destroy
    Node* evict() {
        Node* n = oldest_;
        if (!n) return nullptr;
        unlink(n);
        Node** s = slot(n->hash);
        while (*s != n) s = &(*s)->next;
        *s = n->next, --count_;
        return n;
    }

private:
    Node** slot(uint64_t hash) { return &buckets_[(hash ^ hash >> 32) & (buckets_.size() - 1)]; }

    void unlink(Node* n) {
        (n->older ? n->older->newer : oldest_) = n->newer;
        (n->newer ? n->newer->older : newest_) = n->older;
        n->older = n->newer = nullptr, unused_ -= n->bytes;
    }

    bool grow() {
        gpu::Vec<Node*> old = static_cast<gpu::Vec<Node*>&&>(buckets_);
        buckets_ = gpu::Vec<Node*>{};
        if (!buckets_.resize(old.empty() ? 64 : old.size() * 2)) return buckets_ = static_cast<gpu::Vec<Node*>&&>(old), !buckets_.empty();
        for (size_t i = 0; i < buckets_.size(); ++i) buckets_[i] = nullptr;
        for (Node* n : old)
            while (n) {
                Node *next = n->next, **s = slot(n->hash);
                n->next = *s, *s = n, n = next;
            }
        return true;
    }

    gpu::Vec<Node*> buckets_; // a power of two
    Node *oldest_ = nullptr, *newest_ = nullptr;
    size_t count_ = 0, unused_ = 0;
};

} // namespace fb
