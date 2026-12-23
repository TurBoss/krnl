// BLAKE2s with HKDF on top of it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "blake2.h"
#include "hmac.h"

namespace crypto {

constexpr size_t kBlake2sHash = Blake2s::kHash;

// HKDF of `input` with the chaining key `ck`, giving up to three keys; null for those not wanted. Outputs may alias `ck`.
inline void hkdf_blake2s(const uint8_t ck[kBlake2sHash], const void* input, size_t len, uint8_t* k1, uint8_t* k2 = nullptr, uint8_t* k3 = nullptr) {
    uint8_t prk[kBlake2sHash], t[kBlake2sHash];
    hmac<Blake2s>(prk, ck, kBlake2sHash, input, len);
    size_t have = 0;
    uint8_t n = 0;
    uint8_t* const keys[] = {k1, k2, k3};
    for (uint8_t* k : keys) {
        if (!k) break;
        ++n;
        Hmac<Blake2s>(prk, sizeof(prk)).update(t, have).update(&n, 1).final(t);
        have = sizeof(t);
        __builtin_memcpy(k, t, sizeof(t));
    }
    wipe(prk, sizeof(prk));
    wipe(t, sizeof(t));
}

} // namespace crypto
