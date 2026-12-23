// MD4 hash (RFC 1320), only for the password hash of NTLM
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "block_hash.h"

namespace crypto {

struct Md4Core {
    static constexpr uint32_t kIv[4] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u};
    static constexpr bool kBigEndian = false;

    static void block(uint32_t h[4], const uint8_t* p) {
        static constexpr uint8_t kShift[3][4] = {{3, 7, 11, 19}, {3, 5, 9, 13}, {3, 9, 11, 15}};
        static constexpr uint8_t kReverse[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
        uint32_t x[16];
        for (size_t i = 0; i < 16; ++i) x[i] = abi::rd_le32(p + 4 * i);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        for (size_t i = 0; i < 48; ++i) {
            const size_t round = i / 16, k = i % 16;
            uint32_t f;
            if (round == 0) f = ((b & c) | (~b & d)) + x[k];
            else if (round == 1) f = ((b & c) | (b & d) | (c & d)) + x[k / 4 + k % 4 * 4] + 0x5A827999u;
            else f = (b ^ c ^ d) + x[kReverse[k]] + 0x6ED9EBA1u;
            const uint32_t t = rotl(a + f, kShift[round][k % 4]);
            a = d, d = c, c = b, b = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d;
        wipe(x, sizeof(x));
    }
};
using Md4 = BlockHash<Md4Core>;

} // namespace crypto
