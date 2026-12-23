// BLAKE2s hash (RFC 7693), plain and keyed, with HMAC and HKDF on top of it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "wipe.h"

namespace crypto {

constexpr size_t kBlake2sHash = 32, kBlake2sBlock = 64;

class Blake2s {
public:
    // `out` of 1 to 32 bytes; `key_len` of at most 32.
    explicit Blake2s(size_t out = kBlake2sHash, const uint8_t* key = nullptr, size_t key_len = 0) : out_(out) {
        for (size_t i = 0; i < 8; ++i) h_[i] = kIv[i];
        h_[0] ^= 0x01010000u ^ static_cast<uint32_t>(key_len << 8) ^ static_cast<uint32_t>(out);
        if (!key_len) return;
        __builtin_memcpy(buf_, key, key_len);
        __builtin_memset(buf_ + key_len, 0, kBlake2sBlock - key_len);
        n_ = kBlake2sBlock;
    }
    ~Blake2s() { wipe(this, sizeof(*this)); }
    Blake2s(const Blake2s&) = delete;
    Blake2s& operator=(const Blake2s&) = delete;

    Blake2s& update(const void* data, size_t len) {
        auto* p = static_cast<const uint8_t*>(data);
        while (len) {
            if (n_ == kBlake2sBlock) { // the last block waits, as it is marked
                compress(kBlake2sBlock, false);
                n_ = 0;
            }
            const size_t part = len < kBlake2sBlock - n_ ? len : kBlake2sBlock - n_;
            __builtin_memcpy(buf_ + n_, p, part);
            n_ += part, p += part, len -= part;
        }
        return *this;
    }

    void final(uint8_t* out) {
        __builtin_memset(buf_ + n_, 0, kBlake2sBlock - n_);
        compress(n_, true);
        for (size_t i = 0; i < out_; ++i) out[i] = static_cast<uint8_t>(h_[i / 4] >> (8 * (i % 4)));
    }

private:
    static constexpr uint32_t kIv[8] = {0x6A09E667u, 0xBB67AE85u, 0x3C6EF372u, 0xA54FF53Au,
                                        0x510E527Fu, 0x9B05688Cu, 0x1F83D9ABu, 0x5BE0CD19u};
    static constexpr uint8_t kSigma[10][16] = {
        {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}, {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
        {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4}, {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
        {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13}, {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
        {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11}, {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
        {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5}, {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0}};

    void compress(size_t bytes, bool last) {
        uint32_t m[16], v[16];
        total_ += bytes;
        for (size_t i = 0; i < 16; ++i) m[i] = abi::rd_le32(buf_ + 4 * i);
        for (size_t i = 0; i < 8; ++i) v[i] = h_[i], v[8 + i] = kIv[i];
        v[12] ^= static_cast<uint32_t>(total_), v[13] ^= static_cast<uint32_t>(total_ >> 32);
        if (last) v[14] = ~v[14];
        auto turn = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
        auto mix = [&](int a, int b, int c, int d, uint32_t x, uint32_t y) {
            v[a] += v[b] + x, v[d] = turn(v[d] ^ v[a], 16), v[c] += v[d], v[b] = turn(v[b] ^ v[c], 12);
            v[a] += v[b] + y, v[d] = turn(v[d] ^ v[a], 8), v[c] += v[d], v[b] = turn(v[b] ^ v[c], 7);
        };
        for (const auto& s : kSigma) {
            for (int k = 0; k < 4; ++k) mix(k, 4 + k, 8 + k, 12 + k, m[s[2 * k]], m[s[2 * k + 1]]);
            for (int k = 0; k < 4; ++k) mix(k, 4 + (k + 1) % 4, 8 + (k + 2) % 4, 12 + (k + 3) % 4, m[s[8 + 2 * k]], m[s[9 + 2 * k]]);
        }
        for (size_t i = 0; i < 8; ++i) h_[i] ^= v[i] ^ v[8 + i];
        wipe(m, sizeof(m));
        wipe(v, sizeof(v));
    }

    uint32_t h_[8];
    uint64_t total_ = 0;
    uint8_t buf_[kBlake2sBlock];
    size_t n_ = 0, out_;
};

// HMAC with a 32-byte key over two parts.
inline void hmac_blake2s(uint8_t out[kBlake2sHash], const uint8_t key[kBlake2sHash], const void* a, size_t an, const void* b = nullptr, size_t bn = 0) {
    uint8_t pad[kBlake2sBlock], inner[kBlake2sHash];
    for (size_t i = 0; i < kBlake2sBlock; ++i) pad[i] = static_cast<uint8_t>((i < kBlake2sHash ? key[i] : 0) ^ 0x36u);
    Blake2s().update(pad, sizeof(pad)).update(a, an).update(b, bn).final(inner);
    for (uint8_t& x : pad) x ^= 0x36u ^ 0x5Cu;
    Blake2s().update(pad, sizeof(pad)).update(inner, sizeof(inner)).final(out);
    wipe(pad, sizeof(pad));
    wipe(inner, sizeof(inner));
}

// HKDF of `input` with the chaining key `ck`, giving up to three keys; null for those not wanted. Outputs may alias `ck`.
inline void hkdf_blake2s(const uint8_t ck[kBlake2sHash], const void* input, size_t len, uint8_t* k1, uint8_t* k2 = nullptr, uint8_t* k3 = nullptr) {
    uint8_t prk[kBlake2sHash], t[kBlake2sHash];
    hmac_blake2s(prk, ck, input, len);
    size_t have = 0;
    uint8_t n = 0;
    uint8_t* const keys[] = {k1, k2, k3};
    for (uint8_t* k : keys) {
        if (!k) break;
        ++n;
        hmac_blake2s(t, prk, t, have, &n, 1);
        have = sizeof(t);
        __builtin_memcpy(k, t, sizeof(t));
    }
    wipe(prk, sizeof(prk));
    wipe(t, sizeof(t));
}

} // namespace crypto
