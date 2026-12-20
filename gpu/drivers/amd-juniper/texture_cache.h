// Batch-local Evergreen texture staging.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/pipe.h"

namespace fb::juniper {

// The server drains before storage writes and attachment changes. Scratch
// grows monotonically until that drain. Never retain entries across batches.
struct TextureCache {
    struct Entry {
        gpu::pipe::Mem mem;
        uint32_t width, height, pitch, align, levels, first, last, serial;
        uint64_t base, mip;
    };
    static constexpr uint32_t capacity = 12;
    Entry entries[capacity];
    uint32_t count = 0, pending = 0, hits = 0, reused = 0;

    // A later shader or ring failure can abandon the current draw's scratch.
    // Only publish entries after the caller commits the command prefix.
    void begin() { pending = count; reused = 0; }
    void commit() { count = pending; hits += reused; }

    const Entry* find(const gpu::pipe::Texture& t, uint32_t end) {
        for (uint32_t i = 0; i < pending; ++i) {
            const auto& e = entries[i];
            // All accepted formats use the same four-byte layout. Swizzle
            // and sampler registers are emitted anew on every binding.
            if (t.mem.vram == e.mem.vram && t.mem.size == e.mem.size && t.serial == e.serial &&
                t.width == e.width && t.height == e.height && t.row_align == e.align &&
                t.pitch == e.pitch && t.levels == e.levels && t.base_level == e.first && end == e.last) {
                ++reused;
                return &e;
            }
        }
        return nullptr;
    }

    void remember(const gpu::pipe::Texture& t, uint32_t end, uint64_t base, uint64_t mip) {
        if (pending < capacity)
            entries[pending++] = {t.mem, t.width, t.height, t.pitch, t.row_align, t.levels, t.base_level,
                                  end, t.serial, base, mip};
    }
};

} // namespace fb::juniper
