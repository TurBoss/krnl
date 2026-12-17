// Open files and linked request state of a file server, growing with its clients
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"

namespace usr {

// Fids count from 1 and index size() entries from 0. T has a `used` flag; growing moves the entries.
template <class T> class OpenFiles {
public:
    // Index of an unused entry for the caller to fill, -1 when out of memory.
    int32_t free_slot() {
        while (first_free_ < v_.size() && v_[first_free_].used) ++first_free_;
        if (first_free_ == v_.size() && !v_.push(T{})) return -1;
        return static_cast<int32_t>(first_free_);
    }
    bool open(uint32_t fid) const { return fid != 0 && fid <= v_.size() && v_[fid - 1u].used; }
    void close(uint32_t fid) {
        if (!open(fid)) return;
        v_[fid - 1u].used = false;
        if (fid - 1u < first_free_) first_free_ = fid - 1u;
    }
    void close_all() {
        v_.clear();
        first_free_ = 0;
    }
    T& operator[](size_t i) { return v_[i]; }
    size_t size() const { return v_.size(); }

private:
    Vec<T> v_;
    size_t first_free_ = 0; // no unused entry below
};

// What a client's linked requests have reached so far.
struct ClientChain {
    uint32_t client_id = 0;
    uint32_t fid = 0;
    int32_t err = 0;
};

class ClientChains {
public:
    // State of a client, nullptr when out of memory. Valid until the next call.
    ClientChain* get(uint32_t client_id) {
        ClientChain* idle = nullptr; // nothing pending, the same as no entry
        for (ClientChain& c : v_) {
            if (c.client_id == client_id) return &c;
            if (!idle && c.fid == 0 && c.err == 0) idle = &c;
        }
        if (!idle) {
            if (!v_.push(ClientChain{})) return nullptr;
            idle = &v_.back();
        }
        idle->client_id = client_id;
        return idle;
    }

private:
    Vec<ClientChain> v_;
};

} // namespace usr
