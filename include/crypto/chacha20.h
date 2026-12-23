// ChaCha20 stream cipher (RFC 8439) and HChaCha20 key derivation
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "wipe.h"

namespace crypto {

constexpr size_t kChaChaKey = 32, kChaChaBlock = 64;

// `W` is one 32-bit word, or a vector with the same word of several blocks.
template <class W> void chacha20_rounds(W x[16]) {
    auto quarter = [&](int a, int b, int c, int d) {
        x[a] += x[b], x[d] ^= x[a], x[d] = (x[d] << 16) | (x[d] >> 16);
        x[c] += x[d], x[b] ^= x[c], x[b] = (x[b] << 12) | (x[b] >> 20);
        x[a] += x[b], x[d] ^= x[a], x[d] = (x[d] << 8) | (x[d] >> 24);
        x[c] += x[d], x[b] ^= x[c], x[b] = (x[b] << 7) | (x[b] >> 25);
    };
    for (int i = 0; i < 10; ++i) {
        for (int k = 0; k < 4; ++k) quarter(k, 4 + k, 8 + k, 12 + k);
        for (int k = 0; k < 4; ++k) quarter(k, 4 + (k + 1) % 4, 8 + (k + 2) % 4, 12 + (k + 3) % 4);
    }
}

// Constants, key and the last four words: counter and nonce.
inline void chacha20_state(uint32_t s[16], const uint8_t key[kChaChaKey]) {
    s[0] = 0x61707865u, s[1] = 0x3320646Eu, s[2] = 0x79622D32u, s[3] = 0x6B206574u;
    for (size_t i = 0; i < 8; ++i) s[4 + i] = abi::rd_le32(key + 4 * i);
}

inline void chacha20_block(const uint32_t s[16], uint8_t out[kChaChaBlock]) {
    uint32_t x[16];
    __builtin_memcpy(x, s, sizeof(x));
    chacha20_rounds(x);
    for (size_t i = 0; i < 16; ++i) abi::wr_le32(out + 4 * i, x[i] + s[i]);
    wipe(x, sizeof(x));
}

inline void hchacha20(const uint8_t key[kChaChaKey], const uint8_t nonce[16], uint8_t out[kChaChaKey]) {
    uint32_t x[16];
    chacha20_state(x, key);
    for (size_t i = 0; i < 4; ++i) x[12 + i] = abi::rd_le32(nonce + 4 * i);
    chacha20_rounds(x);
    for (size_t i = 0; i < 4; ++i) abi::wr_le32(out + 4 * i, x[i]), abi::wr_le32(out + 16 + 4 * i, x[12 + i]);
    wipe(x, sizeof(x));
}

// Encrypts or decrypts `n` bytes; `dst` may be `src`.
inline void chacha20_xor(const uint8_t key[kChaChaKey], const uint8_t nonce[12], uint32_t counter, uint8_t* dst, const uint8_t* src, size_t n) {
    typedef uint32_t Four __attribute__((vector_size(16)));
    uint32_t s[16];
    chacha20_state(s, key);
    s[12] = counter;
    for (size_t i = 0; i < 3; ++i) s[13 + i] = abi::rd_le32(nonce + 4 * i);
    if (n >= 4 * kChaChaBlock) {
        Four x[16];
        for (; n >= 4 * kChaChaBlock; n -= 4 * kChaChaBlock, dst += 4 * kChaChaBlock, src += 4 * kChaChaBlock, s[12] += 4) {
            for (size_t i = 0; i < 16; ++i) x[i] = Four{s[i], s[i], s[i], s[i]};
            const Four c = x[12] + Four{0, 1, 2, 3};
            x[12] = c;
            chacha20_rounds(x);
            for (size_t i = 0; i < 16; ++i) {
                const Four w = x[i] + (i == 12 ? c : Four{s[i], s[i], s[i], s[i]});
                for (size_t b = 0; b < 4; ++b) {
                    const size_t at = kChaChaBlock * b + 4 * i;
                    abi::wr_le32(dst + at, abi::rd_le32(src + at) ^ w[b]);
                }
            }
        }
        wipe(x, sizeof(x));
    }
    uint8_t block[kChaChaBlock];
    while (n) {
        chacha20_block(s, block);
        ++s[12];
        const size_t part = n < kChaChaBlock ? n : kChaChaBlock;
        for (size_t i = 0; i < part; ++i) dst[i] = src[i] ^ block[i];
        dst += part, src += part, n -= part;
    }
    wipe(block, sizeof(block));
    wipe(s, sizeof(s));
}

} // namespace crypto
