// AES-XTS for disk sectors (IEEE 1619, NIST SP 800-38E), numbered as "plain64"
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "aes.h"

namespace crypto {

class AesXts {
public:
    static constexpr bool key_size_ok(size_t len) { return len == 32 || len == 64; }

    // The key of the data and that of the tweak, 32 or 64 bytes for both
    AesXts(const uint8_t* key, size_t len, aes::Cpu cpu = aes::cpu())
        : encrypt_(key, len / 2, cpu.encrypt), decrypt_(key, len / 2, cpu.decrypt), tweak_(key + len / 2, len / 2, cpu.encrypt) {}

    // Whole sectors of `size` bytes, a multiple of 512; `number` counts units of 512 bytes. `dst` may be `src`.
    void encrypt(uint8_t* dst, const uint8_t* src, size_t len, size_t size, uint64_t number) const {
        for (; len; dst += size, src += size, len -= size, number += size / 512) unit(encrypt_, dst, src, size, number);
    }
    void decrypt(uint8_t* dst, const uint8_t* src, size_t len, size_t size, uint64_t number) const {
        for (; len; dst += size, src += size, len -= size, number += size / 512) unit(decrypt_, dst, src, size, number);
    }

    // One data unit; `len` is a multiple of 16, as there is no ciphertext stealing.
    template <class Cipher> void unit(const Cipher& cipher, uint8_t* dst, const uint8_t* src, size_t len, uint64_t number) const {
        constexpr size_t kBatch = 8, kBytes = kBatch * kAesBlock;
        uint64_t t[2] = {abi::cpu_to_le64(number), 0}, mask[2 * kBatch];
        auto* tweak = reinterpret_cast<uint8_t*>(t);
        tweak_.encrypt(tweak, tweak);
        uint64_t lo = abi::le64_to_cpu(t[0]), hi = abi::le64_to_cpu(t[1]);
        auto next = [&](size_t n) {
            for (size_t i = 0; i < n; ++i) {
                mask[2 * i] = abi::cpu_to_le64(lo), mask[2 * i + 1] = abi::cpu_to_le64(hi);
                const uint64_t carry = 0x87 & -(hi >> 63); // twice in GF(2^128)
                hi = hi << 1 | lo >> 63, lo = lo << 1 ^ carry;
            }
            return reinterpret_cast<const uint8_t*>(mask);
        };
        for (; len >= kBytes; dst += kBytes, src += kBytes, len -= kBytes) cipher.template crypt<kBatch>(src, dst, next(kBatch));
        for (; len; dst += kAesBlock, src += kAesBlock, len -= kAesBlock) cipher.template crypt<1>(src, dst, next(1));
    }

    const Aes& encryption() const { return encrypt_; }
    const AesDecrypt& decryption() const { return decrypt_; }

private:
    Aes encrypt_;
    AesDecrypt decrypt_;
    Aes tweak_;
};

} // namespace crypto
