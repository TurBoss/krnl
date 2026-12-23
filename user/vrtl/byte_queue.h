// vrtl: a queue of bytes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"

#include <stdint.h>

namespace vrtl {

// Bytes in order: more at the end, consumed from the front
class ByteQueue {
public:
    size_t size() const { return _bytes.size() - _head; }
    const uint8_t* data() const { return _bytes.data() + _head; }
    bool append(const uint8_t* p, size_t n) { return _bytes.append(p, n); }
    void consume(size_t n) {
        _head += n;
        if (_head == _bytes.size()) return clear();
        if (_head < _bytes.size() / 2) return;
        const size_t left = size();
        __builtin_memmove(_bytes.data(), data(), left);
        _bytes.resize(left);
        _head = 0;
    }
    void clear() { _bytes.clear(), _head = 0; }

private:
    usr::Vec<uint8_t> _bytes;
    size_t _head = 0;
};

} // namespace vrtl
