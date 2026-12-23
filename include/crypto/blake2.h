// BLAKE2b and BLAKE2s hashes (RFC 7693), plain and keyed
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "block_hash.h"

namespace crypto {

template <class Word> class Blake2 {
    static constexpr bool kB = sizeof(Word) == 8;

public:
    static constexpr size_t kHash = 8 * sizeof(Word), kBlock = 16 * sizeof(Word);

    // `out` of 1 to kHash bytes; `key_len` of at most kHash.
    explicit Blake2(size_t out = kHash, const uint8_t* key = nullptr, size_t key_len = 0) : out_(out) {
        for (size_t i = 0; i < 8; ++i) h_[i] = iv(i);
        h_[0] ^= 0x01010000u ^ static_cast<uint32_t>(key_len << 8) ^ static_cast<uint32_t>(out);
        if (!key_len) return;
        __builtin_memcpy(buf_, key, key_len);
        __builtin_memset(buf_ + key_len, 0, kBlock - key_len);
        n_ = kBlock;
    }
    ~Blake2() { wipe(this, sizeof(*this)); }
    Blake2(const Blake2&) = delete;
    Blake2& operator=(const Blake2&) = delete;

    Blake2& update(const void* data, size_t len) {
        auto* p = static_cast<const uint8_t*>(data);
        while (len) {
            if (n_ == kBlock) { // the last block waits, as it is marked
                compress(kBlock, false);
                n_ = 0;
            }
            const size_t part = len < kBlock - n_ ? len : kBlock - n_;
            __builtin_memcpy(buf_ + n_, p, part);
            n_ += part, p += part, len -= part;
        }
        return *this;
    }

    void final(uint8_t* out) {
        __builtin_memset(buf_ + n_, 0, kBlock - n_);
        compress(n_, true);
        for (size_t i = 0; i < out_; ++i) out[i] = static_cast<uint8_t>(h_[i / sizeof(Word)] >> (8 * (i % sizeof(Word))));
    }

private:
    static constexpr uint64_t kIv[8] = {0x6A09E667F3BCC908u, 0xBB67AE8584CAA73Bu, 0x3C6EF372FE94F82Bu, 0xA54FF53A5F1D36F1u,
                                        0x510E527FADE682D1u, 0x9B05688C2B3E6C1Fu, 0x1F83D9ABFB41BD6Bu, 0x5BE0CD19137E2179u};
    static constexpr Word iv(size_t i) { return static_cast<Word>(kIv[i] >> (64 - 8 * sizeof(Word))); } // BLAKE2s has the upper halves
    static constexpr uint8_t kSigma[10][16] = {
        {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}, {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
        {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4}, {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
        {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13}, {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
        {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11}, {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
        {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5}, {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0}};

    void compress(size_t bytes, bool last) {
        Word m[16], v[16];
        total_ += bytes;
        for (size_t i = 0; i < 16; ++i) {
            if constexpr (kB) m[i] = abi::rd_le64(buf_ + 8 * i);
            else m[i] = abi::rd_le32(buf_ + 4 * i);
        }
        for (size_t i = 0; i < 8; ++i) v[i] = h_[i], v[8 + i] = iv(i);
        v[12] ^= static_cast<Word>(total_);
        if constexpr (!kB) v[13] ^= static_cast<Word>(total_ >> 32);
        if (last) v[14] = ~v[14];
        auto mix = [&](int a, int b, int c, int d, Word x, Word y) {
            v[a] += v[b] + x, v[d] = rotr(v[d] ^ v[a], kB ? 32 : 16), v[c] += v[d], v[b] = rotr(v[b] ^ v[c], kB ? 24 : 12);
            v[a] += v[b] + y, v[d] = rotr(v[d] ^ v[a], kB ? 16 : 8), v[c] += v[d], v[b] = rotr(v[b] ^ v[c], kB ? 63 : 7);
        };
        for (size_t r = 0; r < (kB ? 12 : 10); ++r) {
            const auto& s = kSigma[r % 10];
            for (int k = 0; k < 4; ++k) mix(k, 4 + k, 8 + k, 12 + k, m[s[2 * k]], m[s[2 * k + 1]]);
            for (int k = 0; k < 4; ++k) mix(k, 4 + (k + 1) % 4, 8 + (k + 2) % 4, 12 + (k + 3) % 4, m[s[8 + 2 * k]], m[s[9 + 2 * k]]);
        }
        for (size_t i = 0; i < 8; ++i) h_[i] ^= v[i] ^ v[8 + i];
        wipe(m, sizeof(m));
        wipe(v, sizeof(v));
    }

    Word h_[8];
    uint64_t total_ = 0;
    uint8_t buf_[kBlock];
    size_t n_ = 0, out_;
};

using Blake2b = Blake2<uint64_t>;
using Blake2s = Blake2<uint32_t>;

} // namespace crypto
