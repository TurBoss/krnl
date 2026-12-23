// Ring buffer of the streams that net-srv hands out by reads
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "net.h"

namespace net {

template <size_t kBytes> class ByteRing {
public:
    size_t used() const { return _used; }
    size_t room() const { return kBytes - _used; }

    void append(const void* src, size_t n) {
        const size_t at = (_head + _used) % kBytes, first = n < kBytes - at ? n : kBytes - at;
        copy_bytes(_data + at, src, first);
        if (first < n) copy_bytes(_data, static_cast<const uint8_t*>(src) + first, n - first);
        _used += n;
    }
    // Copies n of the used bytes at an offset.
    void peek(size_t offset, void* dst, size_t n) const {
        const size_t at = (_head + offset) % kBytes, first = n < kBytes - at ? n : kBytes - at;
        copy_bytes(dst, _data + at, first);
        if (first < n) copy_bytes(static_cast<uint8_t*>(dst) + first, _data, n - first);
    }
    void consume(size_t n) { _head = (_head + n) % kBytes, _used -= n; }

private:
    size_t _head = 0, _used = 0;
    uint8_t _data[kBytes];
};

} // namespace net
