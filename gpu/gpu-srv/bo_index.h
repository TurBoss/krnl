// Handle to slot index of the server's BO table: open addressing with linear probing, grows with the live BOs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"

namespace gpusrv {

class BoIndex {
public:
    static constexpr size_t kNone = ~size_t{0};

    // Room for one more handle: put cannot fail after it
    bool reserve_one() { return (n_ + 1u) * 2u <= tab_.size() || grow(); }
    // Handle 0 is never stored
    bool put(uint32_t handle, size_t slot) {
        if (!handle || !reserve_one()) return false;
        size_t i = home(handle);
        while (tab_[i].handle && tab_[i].handle != handle) i = (i + 1u) & mask();
        n_ += !tab_[i].handle;
        tab_[i] = {handle, static_cast<uint32_t>(slot)};
        return true;
    }
    size_t find(uint32_t handle) const {
        if (!handle || tab_.empty()) return kNone;
        for (size_t i = home(handle); tab_[i].handle; i = (i + 1u) & mask())
            if (tab_[i].handle == handle) return tab_[i].slot;
        return kNone;
    }
    void erase(uint32_t handle) {
        if (!handle || tab_.empty()) return;
        size_t i = home(handle);
        while (tab_[i].handle != handle) {
            if (!tab_[i].handle) return;
            i = (i + 1u) & mask();
        }
        // backward shift: later entries of the run move up unless they would pass their home
        for (size_t j = (i + 1u) & mask(); tab_[j].handle; j = (j + 1u) & mask()) {
            const size_t h = home(tab_[j].handle);
            if (((j - h) & mask()) >= ((j - i) & mask())) tab_[i] = tab_[j], i = j;
        }
        tab_[i] = {};
        --n_;
    }
    size_t size() const { return n_; }

private:
    struct Entry {
        uint32_t handle = 0, slot = 0;
    };
    gpu::Vec<Entry> tab_;
    size_t n_ = 0;

    size_t mask() const { return tab_.size() - 1u; }
    size_t home(uint32_t h) const { return (h * 0x9E3779B1u) & mask(); }
    bool grow() {
        gpu::Vec<Entry> old(static_cast<gpu::Vec<Entry>&&>(tab_));
        tab_ = gpu::Vec<Entry>();
        if (!tab_.resize(old.size() ? old.size() * 2u : 64u)) return tab_ = static_cast<gpu::Vec<Entry>&&>(old), false;
        n_ = 0;
        for (const Entry& e : old)
            if (e.handle) (void)put(e.handle, e.slot);
        return true;
    }
};

} // namespace gpusrv
