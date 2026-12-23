// RC4 stream cipher, only for WEP and WPA
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "wipe.h"

namespace crypto {

class Rc4 {
public:
    Rc4(const uint8_t* key, size_t len) {
        for (size_t i = 0; i < 256; ++i) s_[i] = static_cast<uint8_t>(i);
        uint8_t j = 0;
        for (size_t i = 0; i < 256; ++i) {
            j = static_cast<uint8_t>(j + s_[i] + key[i % len]);
            swap(s_[i], s_[j]);
        }
    }
    ~Rc4() { wipe(this, sizeof(*this)); }
    Rc4(const Rc4&) = delete;
    Rc4& operator=(const Rc4&) = delete;

    void skip(size_t n) {
        while (n--) (void)next();
    }

    // Encrypts or decrypts; `dst` may be `src`.
    void crypt(uint8_t* dst, const uint8_t* src, size_t n) {
        for (size_t i = 0; i < n; ++i) dst[i] = src[i] ^ next();
    }

private:
    static void swap(uint8_t& a, uint8_t& b) {
        const uint8_t t = a;
        a = b, b = t;
    }
    uint8_t next() {
        j_ = static_cast<uint8_t>(j_ + s_[++i_]);
        swap(s_[i_], s_[j_]);
        return s_[static_cast<uint8_t>(s_[i_] + s_[j_])];
    }

    uint8_t s_[256], i_ = 0, j_ = 0;
};

} // namespace crypto
