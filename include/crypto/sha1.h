// SHA-1 hash (FIPS 180-4), only for the protocols that prescribe it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "block_hash.h"

namespace crypto {

struct Sha1Core {
    static constexpr uint32_t kIv[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    static constexpr bool kBigEndian = true;

    static void block(uint32_t h[5], const uint8_t* p) {
        uint32_t w[80];
        for (size_t i = 0; i < 16; ++i) w[i] = abi::rd_be32(p + 4 * i);
        for (size_t i = 16; i < 80; ++i) w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (size_t i = 0; i < 80; ++i) {
            uint32_t f;
            if (i < 20) f = ((b & c) | (~b & d)) + 0x5A827999u;
            else if (i < 40) f = (b ^ c ^ d) + 0x6ED9EBA1u;
            else if (i < 60) f = ((b & c) | (b & d) | (c & d)) + 0x8F1BBCDCu;
            else f = (b ^ c ^ d) + 0xCA62C1D6u;
            const uint32_t t = rotl(a, 5) + f + e + w[i];
            e = d, d = c, c = rotl(b, 30), b = a, a = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
        wipe(w, sizeof(w));
    }
};
using Sha1 = BlockHash<Sha1Core>;

} // namespace crypto
