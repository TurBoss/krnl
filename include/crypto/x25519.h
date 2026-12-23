// X25519 key agreement (RFC 7748), in constant time and without 128-bit arithmetic
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "wipe.h"

namespace crypto {

constexpr size_t kX25519Key = 32;

// Element of GF(2^255 - 19): limbs of 26 and 25 bits in turn, signed. Results of products are carried to half a
// limb, sums and differences of two of them are not, and may be factors.
class Fe {
public:
    int32_t v[10]{};

    static Fe small(int32_t x) {
        Fe r;
        r.v[0] = x;
        return r;
    }
    static Fe load(const uint8_t b[32]) { // ignores the highest bit
        Fe r;
        for (size_t i = 0, bit = 0; i < 10; bit += bits(i), ++i) {
            uint64_t w = 0;
            for (size_t k = 0; k < 5 && bit / 8 + k < 32; ++k) w |= static_cast<uint64_t>(b[bit / 8 + k]) << (8 * k);
            r.v[i] = static_cast<int32_t>((w >> (bit % 8)) & ((1u << bits(i)) - 1));
        }
        return r;
    }

    friend Fe operator+(const Fe& a, const Fe& b) {
        Fe r;
        for (size_t i = 0; i < 10; ++i) r.v[i] = a.v[i] + b.v[i];
        return r;
    }
    friend Fe operator-(const Fe& a, const Fe& b) {
        Fe r;
        for (size_t i = 0; i < 10; ++i) r.v[i] = a.v[i] - b.v[i];
        return r;
    }
    friend Fe operator*(const Fe& a, const Fe& b) {
        int64_t h[10]{};
        int32_t over[10]; // 2^255 = 19
        for (size_t k = 0; k < 10; ++k) over[k] = 19 * b.v[k];
        for (size_t i = 0; i < 10; ++i) {
            const int32_t twice = 2 * a.v[i]; // two odd limbs meet half a bit above their sum
            for (size_t k = 0; k < 10; ++k) {
                const int64_t x = i & k & 1 ? twice : a.v[i];
                if (i + k < 10) h[i + k] += x * b.v[k];
                else h[i + k - 10] += x * over[k];
            }
        }
        return carry(h);
    }
    Fe times(int32_t n) const {
        int64_t h[10];
        for (size_t i = 0; i < 10; ++i) h[i] = static_cast<int64_t>(v[i]) * n;
        return carry(h);
    }
    Fe inverse() const { // to the power of 2^255 - 21
        Fe r = small(1);
        for (int i = 254; i >= 0; --i) {
            r = r * r;
            if (i != 2 && i != 4) r = r * *this;
        }
        return r;
    }
    static void swap(Fe& a, Fe& b, uint32_t yes) {
        const uint32_t mask = 0u - yes;
        for (size_t i = 0; i < 10; ++i) {
            const uint32_t d = (static_cast<uint32_t>(a.v[i]) ^ static_cast<uint32_t>(b.v[i])) & mask;
            a.v[i] = static_cast<int32_t>(static_cast<uint32_t>(a.v[i]) ^ d);
            b.v[i] = static_cast<int32_t>(static_cast<uint32_t>(b.v[i]) ^ d);
        }
    }

    void store(uint8_t out[32]) const {
        uint32_t t[10];
        // 2p on top makes every limb positive
        for (size_t i = 0; i < 10; ++i) t[i] = static_cast<uint32_t>(v[i] + 2 * ((1 << bits(i)) - (i ? 1 : 19)));
        for (int round = 0; round < 3; ++round) t[0] += 19 * chain(t);
        // One more p comes off if adding 19 reaches 2^255.
        uint32_t s[10];
        __builtin_memcpy(s, t, sizeof(s));
        s[0] += 19;
        t[0] += 19 * chain(s);
        (void)chain(t);
        uint64_t acc = 0;
        size_t have = 0, n = 0;
        for (size_t i = 0; i < 10; ++i) {
            acc |= static_cast<uint64_t>(t[i]) << have;
            for (have += bits(i); have >= 8; have -= 8, acc >>= 8) out[n++] = static_cast<uint8_t>(acc);
        }
        out[n] = static_cast<uint8_t>(acc);
        wipe(t, sizeof(t));
        wipe(s, sizeof(s));
    }

private:
    static constexpr size_t bits(size_t i) { return i & 1 ? 25 : 26; }
    static uint32_t chain(uint32_t t[10]) { // returns what is above 2^255
        uint32_t c = 0;
        for (size_t i = 0; i < 10; ++i) t[i] += c, c = t[i] >> bits(i), t[i] &= (1u << bits(i)) - 1;
        return c;
    }
    static Fe carry(int64_t h[10]) {
        auto step = [&](size_t i) {
            const int64_t c = (h[i] + (int64_t{1} << (bits(i) - 1))) >> bits(i);
            h[i] -= c * (int64_t{1} << bits(i));
            if (i < 9) h[i + 1] += c;
            else h[0] += 19 * c;
        };
        for (size_t i = 0; i < 10; ++i) step(i);
        step(0);
        Fe r;
        for (size_t i = 0; i < 10; ++i) r.v[i] = static_cast<int32_t>(h[i]);
        return r;
    }
};

// Multiplies `point` by `scalar`; false if the result is zero, which is no secret.
[[nodiscard]] inline bool x25519(uint8_t out[kX25519Key], const uint8_t scalar[kX25519Key], const uint8_t point[kX25519Key]) {
    uint8_t e[kX25519Key];
    __builtin_memcpy(e, scalar, sizeof(e));
    e[0] &= 248, e[31] = static_cast<uint8_t>((e[31] & 127) | 64);
    const Fe x1 = Fe::load(point);
    Fe x2 = Fe::small(1), z2, x3 = x1, z3 = Fe::small(1);
    uint32_t swapped = 0;
    for (int i = 254; i >= 0; --i) {
        const uint32_t bit = (e[i / 8] >> (i % 8)) & 1u;
        Fe::swap(x2, x3, swapped ^ bit);
        Fe::swap(z2, z3, swapped ^ bit);
        swapped = bit;
        const Fe a = x2 + z2, b = x2 - z2, da = (x3 - z3) * a, cb = (x3 + z3) * b;
        const Fe aa = a * a, bb = b * b, d = aa - bb, sum = da + cb, diff = da - cb;
        x3 = sum * sum;
        z3 = diff * diff * x1;
        x2 = aa * bb;
        z2 = d * (aa + d.times(121665));
    }
    Fe::swap(x2, x3, swapped);
    Fe::swap(z2, z3, swapped);
    (x2 * z2.inverse()).store(out);
    static constexpr uint8_t kZero[kX25519Key]{};
    wipe(e, sizeof(e));
    wipe(&x2, sizeof(x2)), wipe(&z2, sizeof(z2)), wipe(&x3, sizeof(x3)), wipe(&z3, sizeof(z3));
    return !equal(out, kZero, sizeof(kZero));
}

inline void x25519_clamp(uint8_t key[kX25519Key]) { key[0] &= 248, key[31] = static_cast<uint8_t>((key[31] & 127) | 64); }

[[nodiscard]] inline bool x25519_public(uint8_t out[kX25519Key], const uint8_t secret[kX25519Key]) {
    static constexpr uint8_t kBase[kX25519Key] = {9};
    return x25519(out, secret, kBase);
}

} // namespace crypto
