// SipHash (Aumasson and Bernstein, 2012) over 64-bit words, for hash tables with keys from the network
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace crypto {

// kRounds per word and kLast at the end. For little-endian words the result is that of the 8 * n bytes.
template <int kRounds, int kLast> inline uint64_t siphash(const uint64_t key[2], const uint64_t* w, size_t n) {
    uint64_t a = key[0] ^ 0x736F6D6570736575u, b = key[1] ^ 0x646F72616E646F6Du;
    uint64_t c = key[0] ^ 0x6C7967656E657261u, d = key[1] ^ 0x7465646279746573u;
    auto rotl = [](uint64_t v, int by) { return v << by | v >> (64 - by); };
    auto mix = [&](int rounds) {
        while (rounds--) {
            a += b, b = rotl(b, 13) ^ a, a = rotl(a, 32);
            c += d, d = rotl(d, 16) ^ c;
            a += d, d = rotl(d, 21) ^ a;
            c += b, b = rotl(b, 17) ^ c, c = rotl(c, 32);
        }
    };
    for (size_t i = 0; i <= n; ++i) {
        const uint64_t m = i < n ? w[i] : static_cast<uint64_t>(8 * n) << 56;
        d ^= m;
        mix(kRounds);
        a ^= m;
    }
    c ^= 0xFFu;
    mix(kLast);
    return a ^ b ^ c ^ d;
}

} // namespace crypto
