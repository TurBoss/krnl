// PCM conversion between the formats of programs and of the hardware, by way of a sum for the mixer
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "common/vec.h"

namespace snd {

struct PcmFormat {
    uint32_t rate = 48000;
    uint32_t channels = 2;
    uint32_t bits = 16; // 8 unsigned, 16, 24 in 3 bytes or 32 signed, little-endian
    uint32_t frame() const { return channels * (bits / 8u); }
    uint32_t bytes(uint32_t ms) const { return static_cast<uint32_t>(uint64_t{rate} * ms / 1000u) * frame(); }
    bool operator==(const PcmFormat& o) const { return rate == o.rate && channels == o.channels && bits == o.bits; }
};

// Samples in a sum have 24 bits, which leaves room for 128 streams.
constexpr uint32_t kSumBits = 24;

inline int32_t pcm_decode(const uint8_t* s, uint32_t bits) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < bits / 8u; ++i) v |= static_cast<uint32_t>(s[i]) << (32u - bits + 8u * i);
    return static_cast<int32_t>(bits == 8u ? v ^ 0x80000000u : v) >> (32u - kSumBits);
}

// n samples of a sum, limited to what the format holds
inline void pcm_encode(const int32_t* sum, size_t n, uint32_t bits, uint8_t* out) {
    constexpr int32_t kMax = (1 << (kSumBits - 1u)) - 1;
    for (size_t k = 0; k < n; ++k) {
        const int32_t s = sum[k] > kMax ? kMax : sum[k] < -kMax - 1 ? -kMax - 1 : sum[k];
        uint32_t v = static_cast<uint32_t>(s) << (32u - kSumBits);
        if (bits == 8u) v ^= 0x80000000u;
        for (uint32_t i = 0; i < bits / 8u; ++i) *out++ = static_cast<uint8_t>(v >> (32u - bits + 8u * i));
    }
}

// Adds a stream to a sum. The position between two frames stays for the next call.
class PcmReader {
public:
    bool set(const PcmFormat& in, uint32_t rate, uint32_t channels) {
        _in = in, _rate = rate, _channels = channels, _at = 0;
        return _last.resize(channels) && _next.resize(channels) && (restart(), true);
    }
    void restart() { _at = _rate, _primed = false; }

    // Whole frames of p[0, n) for up to `frames` of the sum: returns how many it has made, `used` are the bytes behind it.
    size_t add(const uint8_t* p, size_t n, uint32_t gain, int32_t* sum, size_t frames, size_t& used) {
        const size_t size = _in.frame(), have = n / size;
        size_t from = 0, made = 0;
        if (_in.rate == _rate) {
            made = have < frames ? have : frames;
            for (size_t f = 0; f < made; ++f, p += size)
                for (uint32_t c = 0; c < _channels; ++c) *sum++ += scale(sample(p, c), gain);
            return used = made * size, made;
        }
        // Linear between two frames of the program; _at counts from the first one in 1 / _rate
        for (; made < frames; ++made, _at += _in.rate) {
            for (; _at >= _rate; ++from) {
                if (from == have) return used = from * size, made;
                for (uint32_t c = 0; c < _channels; ++c) {
                    const int32_t s = sample(p + from * size, c);
                    _last[c] = _primed ? _next[c] : s, _next[c] = s;
                }
                if (_primed) _at -= _rate;
                else _at = 0, _primed = true;
            }
            for (uint32_t c = 0; c < _channels; ++c)
                *sum++ += scale(static_cast<int32_t>(_last[c] + (int64_t{_next[c]} - _last[c]) * static_cast<int64_t>(_at) / _rate), gain);
        }
        return used = from * size, made;
    }

private:
    static int32_t scale(int32_t s, uint32_t gain) { return gain == 100u ? s : static_cast<int32_t>(int64_t{s} * gain / 100); }
    // One channel goes to all, two are mixed for one, others without a counterpart are silent
    int32_t sample(const uint8_t* frame, uint32_t c) const {
        const uint32_t size = _in.bits / 8u;
        if (_in.channels == 1) return pcm_decode(frame, _in.bits);
        if (_channels == 1) return (pcm_decode(frame, _in.bits) + pcm_decode(frame + size, _in.bits)) / 2;
        return c < _in.channels ? pcm_decode(frame + c * size, _in.bits) : 0;
    }

    PcmFormat _in{};
    uint32_t _rate = 48000, _channels = 2;
    usr::Vec<int32_t> _last{}, _next{};
    uint64_t _at = 0;
    bool _primed = false;
};

} // namespace snd
