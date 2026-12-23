// ChaCha20-Poly1305 and XChaCha20-Poly1305 authenticated encryption (RFC 8439)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "chacha20.h"

namespace crypto {

constexpr size_t kAeadTag = 16;

class Poly1305 {
public:
    explicit Poly1305(const uint8_t key[32]) {
        for (size_t i = 0; i < 5; ++i) r_[i] = limb(key, i);
        r_[1] &= 0x3FFFF03u, r_[2] &= 0x3FFC0FFu, r_[3] &= 0x3F03FFFu, r_[4] &= 0x00FFFFFu;
        for (size_t i = 0; i < 4; ++i) s_[i] = abi::rd_le32(key + 16 + 4 * i);
    }
    ~Poly1305() { wipe(this, sizeof(*this)); }
    Poly1305(const Poly1305&) = delete;
    Poly1305& operator=(const Poly1305&) = delete;

    void update(const uint8_t* p, size_t n) {
        while (n) {
            if (!n_ && n >= 16) {
                const size_t whole = n & ~size_t{15};
                blocks(p, whole, 1u << 24);
                p += whole, n -= whole;
                continue;
            }
            buf_[n_++] = *p++, --n;
            if (n_ == 16) blocks(buf_, 16, 1u << 24), n_ = 0;
        }
    }
    void pad() { // with zeros to a whole block
        if (!n_) return;
        __builtin_memset(buf_ + n_, 0, 16 - n_);
        blocks(buf_, 16, 1u << 24);
        n_ = 0;
    }

    void final(uint8_t tag[kAeadTag]) {
        if (n_) {
            buf_[n_] = 1;
            __builtin_memset(buf_ + n_ + 1, 0, 15 - n_);
            blocks(buf_, 16, 0);
        }
        uint32_t c = 0, g[5];
        for (int round = 0; round < 2; ++round) {
            for (uint32_t& x : h_) x += c, c = x >> 26, x &= kMask;
            c *= 5;
        }
        h_[0] += c;
        // h - (2^130 - 5) if that is not negative, chosen without a branch
        c = 5;
        for (size_t i = 0; i < 5; ++i) g[i] = h_[i] + c, c = g[i] >> 26, g[i] &= kMask;
        const uint32_t take = 0u - c;
        for (size_t i = 0; i < 5; ++i) h_[i] = (h_[i] & ~take) | (g[i] & take);
        const uint32_t w[4] = {h_[0] | h_[1] << 26, h_[1] >> 6 | h_[2] << 20, h_[2] >> 12 | h_[3] << 14, h_[3] >> 18 | h_[4] << 8};
        uint64_t sum = 0;
        for (size_t i = 0; i < 4; ++i) {
            sum += static_cast<uint64_t>(w[i]) + s_[i];
            abi::wr_le32(tag + 4 * i, static_cast<uint32_t>(sum));
            sum >>= 32;
        }
        wipe(g, sizeof(g));
    }

private:
    static constexpr uint32_t kMask = (1u << 26) - 1;
    // Bits 26 * i and up of 16 bytes.
    static uint32_t limb(const uint8_t* p, size_t i) {
        static constexpr uint8_t kAt[5] = {0, 3, 6, 9, 12}, kShift[5] = {0, 2, 4, 6, 8};
        return (abi::rd_le32(p + kAt[i]) >> kShift[i]) & kMask;
    }

    // h = (h + block) * r mod 2^130 - 5, in limbs of 26 bits
    void blocks(const uint8_t* p, size_t n, uint32_t top) {
        const uint64_t r0 = r_[0], r1 = r_[1], r2 = r_[2], r3 = r_[3], r4 = r_[4];
        const uint64_t f1 = r1 * 5, f2 = r2 * 5, f3 = r3 * 5, f4 = r4 * 5;
        uint32_t h0 = h_[0], h1 = h_[1], h2 = h_[2], h3 = h_[3], h4 = h_[4];
        for (; n; p += 16, n -= 16) {
            h0 += limb(p, 0), h1 += limb(p, 1), h2 += limb(p, 2), h3 += limb(p, 3), h4 += limb(p, 4) | top;
            uint64_t d0 = h0 * r0 + h1 * f4 + h2 * f3 + h3 * f2 + h4 * f1;
            uint64_t d1 = h0 * r1 + h1 * r0 + h2 * f4 + h3 * f3 + h4 * f2;
            uint64_t d2 = h0 * r2 + h1 * r1 + h2 * r0 + h3 * f4 + h4 * f3;
            uint64_t d3 = h0 * r3 + h1 * r2 + h2 * r1 + h3 * r0 + h4 * f4;
            uint64_t d4 = h0 * r4 + h1 * r3 + h2 * r2 + h3 * r1 + h4 * r0;
            d1 += d0 >> 26, d2 += d1 >> 26, d3 += d2 >> 26, d4 += d3 >> 26;
            d0 = (d0 & kMask) + (d4 >> 26) * 5;
            h0 = static_cast<uint32_t>(d0) & kMask;
            h1 = (static_cast<uint32_t>(d1) & kMask) + static_cast<uint32_t>(d0 >> 26);
            h2 = static_cast<uint32_t>(d2) & kMask, h3 = static_cast<uint32_t>(d3) & kMask, h4 = static_cast<uint32_t>(d4) & kMask;
        }
        h_[0] = h0, h_[1] = h1, h_[2] = h2, h_[3] = h3, h_[4] = h4;
    }

    uint32_t r_[5], s_[4], h_[5]{};
    uint8_t buf_[16];
    size_t n_ = 0;
};

inline void aead_tag(uint8_t tag[kAeadTag], const uint8_t key[kChaChaKey], const uint8_t nonce[12], const uint8_t* aad, size_t aad_len, const uint8_t* ct, size_t n) {
    uint8_t otk[32]{}, len[16];
    chacha20_xor(key, nonce, 0, otk, otk, sizeof(otk));
    Poly1305 mac(otk);
    mac.update(aad, aad_len);
    mac.pad();
    mac.update(ct, n);
    mac.pad();
    abi::wr_le64(len, aad_len);
    abi::wr_le64(len + 8, n);
    mac.update(len, sizeof(len));
    mac.final(tag);
    wipe(otk, sizeof(otk));
}

// Writes `n` bytes and the tag; `dst` may be `src`.
inline void aead_seal(uint8_t* dst, const uint8_t key[kChaChaKey], const uint8_t nonce[12], const uint8_t* aad, size_t aad_len, const uint8_t* src, size_t n) {
    chacha20_xor(key, nonce, 1, dst, src, n);
    aead_tag(dst + n, key, nonce, aad, aad_len, dst, n);
}

// `n` includes the tag. False, and nothing written, when the tag is wrong.
inline bool aead_open(uint8_t* dst, const uint8_t key[kChaChaKey], const uint8_t nonce[12], const uint8_t* aad, size_t aad_len, const uint8_t* src, size_t n) {
    if (n < kAeadTag) return false;
    uint8_t tag[kAeadTag];
    aead_tag(tag, key, nonce, aad, aad_len, src, n - kAeadTag);
    const bool ok = equal(tag, src + n - kAeadTag, kAeadTag);
    wipe(tag, sizeof(tag));
    if (ok) chacha20_xor(key, nonce, 1, dst, src, n - kAeadTag);
    return ok;
}

struct XKey { // key and nonce of the inner cipher for a 24-byte nonce
    uint8_t key[kChaChaKey], nonce[12]{};
    XKey(const uint8_t k[kChaChaKey], const uint8_t xnonce[24]) {
        hchacha20(k, xnonce, key);
        __builtin_memcpy(nonce + 4, xnonce + 16, 8);
    }
    ~XKey() { wipe(this, sizeof(*this)); }
};

inline void xaead_seal(uint8_t* dst, const uint8_t key[kChaChaKey], const uint8_t nonce[24], const uint8_t* aad, size_t aad_len, const uint8_t* src, size_t n) {
    const XKey x(key, nonce);
    aead_seal(dst, x.key, x.nonce, aad, aad_len, src, n);
}

inline bool xaead_open(uint8_t* dst, const uint8_t key[kChaChaKey], const uint8_t nonce[24], const uint8_t* aad, size_t aad_len, const uint8_t* src, size_t n) {
    const XKey x(key, nonce);
    return aead_open(dst, x.key, x.nonce, aad, aad_len, src, n);
}

} // namespace crypto
