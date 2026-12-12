// Compiled shader variant cache keyed by fixed-function state
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/state.h"
#include <stddef.h>
#include <stdint.h>

namespace gpu::core::ir {

// Last-variant fast-path + fixed-size shader cache (inspired by intel-poulsbo SGX dfda8085).
// Avoids rehashing/recompiling when consecutive draws share the same FixedFuncKey.
template <size_t kCap = 16>
struct ShaderVariantCache {
    struct Entry {
        bool     used = false;
        uint32_t key_bits = 0u;
        uint32_t handle = 0u;
    };

    Entry    entries[kCap]{};
    uint32_t last_key_bits = 0xFFFFFFFFu;
    uint32_t last_handle   = 0u;
    size_t   next_evict    = 0u;

    static constexpr uint32_t pack_key(const FixedFuncKey& k) {
        return (k.has_color ? 1u : 0u) |
               (k.has_tex0 ? 2u : 0u) |
               (k.modulate_tex ? 4u : 0u) |
               (k.perspective ? 8u : 0u);
    }

    uint32_t lookup(const FixedFuncKey& k) {
        const uint32_t kb = pack_key(k);
        if (kb == last_key_bits && last_handle != 0u) return last_handle;
        for (size_t i = 0; i < kCap; ++i) {
            if (entries[i].used && entries[i].key_bits == kb) {
                last_key_bits = kb;
                last_handle   = entries[i].handle;
                return last_handle;
            }
        }
        return 0u;
    }

    void insert(const FixedFuncKey& k, uint32_t handle) {
        const uint32_t kb = pack_key(k);
        last_key_bits = kb;
        last_handle   = handle;
        for (size_t i = 0; i < kCap; ++i) {
            if (!entries[i].used || entries[i].key_bits == kb) {
                entries[i] = Entry{true, kb, handle};
                return;
            }
        }
        entries[next_evict] = Entry{true, kb, handle};
        next_evict = (next_evict + 1u) % kCap;
    }
};

} // namespace gpu::core::ir
