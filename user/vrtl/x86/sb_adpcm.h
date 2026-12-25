// vrtl: the compressed samples of the Sound Blaster: 2, 3 or 4 codes in a byte
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace vrtl {

// Each code has a sign and a distance to the last sample in steps, which adapt to it.
class SbAdpcm {
public:
    // codes: in a byte. The bytes that follow a reference start with a sample as it is.
    void start(uint32_t codes, bool reference) {
        if (reference || codes != _codes) _left = _step = 0; // else it goes on
        _codes = codes, _reference = reference;
    }
    bool empty() const { return !_left; }
    void put(uint8_t byte) {
        _byte = byte, _left = _reference ? 1u : _codes;
    }
    uint8_t next() {
        const uint32_t index = _codes - _left;
        --_left;
        if (_reference) return _reference = false, _sample = _byte;
        // From the highest bits on; the third one of three has only two bits.
        const uint32_t bits = _codes == 2 ? 4 : _codes == 4 ? 2 : index < 2 ? 3 : 2;
        const uint32_t shift = _codes == 3 ? (index < 2 ? 5u - index * 3u : 0u) : 8u - (index + 1u) * bits;
        const uint32_t code = _byte >> shift & ((1u << bits) - 1u), sign = code >> (bits - 1u), distance = code & ((1u << (bits - 1u)) - 1u);
        const int32_t by = static_cast<int32_t>(distance << (_step + (_codes == 4 ? 2u : 0u))), v = sign ? _sample - by : _sample + by;
        _sample = static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v);
        if (distance >= 2u * bits - 3u) _step += _step < 3u;
        else if (!distance) _step -= _step > 0u;
        return _sample;
    }

private:
    uint32_t _codes = 2, _left = 0, _step = 0;
    uint8_t _byte = 0, _sample = 0x80;
    bool _reference = false;
};

} // namespace vrtl
