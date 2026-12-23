// AES-128 block cipher (FIPS 197), with the instructions of the CPU where it has them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "wipe.h"

#if defined(__x86_64__) || defined(__aarch64__) || (!__STDC_HOSTED__ && defined(__riscv) && __riscv_xlen == 64)
#define CRYPTO_AES_HW 1
#endif
#if defined(CRYPTO_AES_HW) && !__STDC_HOSTED__
#include "abi/vdso.h"
#endif
#if defined(__x86_64__)
#include <cpuid.h>
#include <wmmintrin.h>
#elif defined(__aarch64__)
#include <arm_neon.h>
#if __STDC_HOSTED__ && defined(__linux__)
#include <sys/auxv.h>
#include <asm/hwcap.h>
#endif
#endif

namespace crypto {

constexpr size_t kAesBlock = 16, kAes128Rounds = 10;

namespace aes {

inline constexpr uint8_t kSbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16,
};

inline constexpr uint8_t kInvSbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d,
};

struct alignas(8) Keys { // a round key per row, in the byte order of AES
    uint8_t k[kAes128Rounds + 1][kAesBlock];
};

inline uint8_t xtime(uint8_t x) { return static_cast<uint8_t>((x << 1) ^ (0x1B & -(x >> 7))); }

inline void expand(Keys& keys, const uint8_t key[16]) {
    __builtin_memcpy(keys.k[0], key, 16);
    uint8_t rcon = 1;
    for (size_t r = 1; r <= kAes128Rounds; ++r, rcon = xtime(rcon)) {
        const uint8_t* prev = keys.k[r - 1];
        uint8_t* next = keys.k[r];
        for (size_t i = 0; i < 4; ++i) next[i] = prev[i] ^ kSbox[prev[12 + (i + 1) % 4]];
        next[0] ^= rcon;
        for (size_t i = 4; i < 16; ++i) next[i] = prev[i] ^ next[i - 4];
    }
}

// Unlike encryption, decryption is an option of its own on RV64.
struct Cpu {
    bool encrypt = false, decrypt = false;
};
inline Cpu cpu() {
#if !defined(CRYPTO_AES_HW)
    return {};
#elif !__STDC_HOSTED__ && defined(__riscv)
    const uint32_t f = abi::vdso_cpu_features();
    return {(f & abi::kCpuAes) != 0, (f & abi::kCpuAesDecrypt) != 0};
#elif !__STDC_HOSTED__
    const bool has = (abi::vdso_cpu_features() & abi::kCpuAes) != 0;
    return {has, has};
#elif defined(__x86_64__)
    unsigned a, b, c, d;
    __cpuid(1, a, b, c, d);
    return {(c & bit_AES) != 0, (c & bit_AES) != 0};
#elif defined(__linux__)
    const bool has = (getauxval(AT_HWCAP) & HWCAP_AES) != 0;
    return {has, has};
#else
    return {};
#endif
}

#if defined(__x86_64__)
__attribute__((target("aes")))
inline void prepare_decrypt(Keys& keys) {
    for (int r = 1; r < 10; ++r) {
        auto* key = reinterpret_cast<__m128i_u*>(keys.k[r]);
        _mm_storeu_si128(key, _mm_aesimc_si128(_mm_loadu_si128(key)));
    }
}

template<bool Decrypt>
__attribute__((target("aes")))
void block_hw(const Keys& ks, const uint8_t* in, uint8_t* out) {
    auto load = [](const uint8_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i_u*>(p)); };
    auto block = _mm_xor_si128(load(in), load(ks.k[0]));
    for (int r = 1; r < 10; ++r) {
        const auto key = load(ks.k[r]);
        block = Decrypt ? _mm_aesdec_si128(block, key) : _mm_aesenc_si128(block, key);
    }
    const auto last = load(ks.k[10]);
    block = Decrypt ? _mm_aesdeclast_si128(block, last) : _mm_aesenclast_si128(block, last);
    _mm_storeu_si128(reinterpret_cast<__m128i_u*>(out), block);
}
#elif defined(__aarch64__)
__attribute__((target("+crypto")))
inline void prepare_decrypt(Keys& keys) {
    for (int r = 1; r < 10; ++r)
        vst1q_u8(keys.k[r], vaesimcq_u8(vld1q_u8(keys.k[r])));
}

template<bool Decrypt>
__attribute__((target("+crypto")))
void block_hw(const Keys& ks, const uint8_t* in, uint8_t* out) {
    // AESE/AESD apply the key before the round, leaving the final XOR separate.
    auto block = vld1q_u8(in);
    for (int r = 0; r < 9; ++r) {
        const auto key = vld1q_u8(ks.k[r]);
        block = Decrypt ? vaesimcq_u8(vaesdq_u8(block, key)) : vaesmcq_u8(vaeseq_u8(block, key));
    }
    const auto last = vld1q_u8(ks.k[9]);
    block = Decrypt ? vaesdq_u8(block, last) : vaeseq_u8(block, last);
    vst1q_u8(out, veorq_u8(block, vld1q_u8(ks.k[10])));
}
#elif !__STDC_HOSTED__ && defined(__riscv) && __riscv_xlen == 64
inline uint64_t load_half(const uint8_t* p) {
    uint64_t v;
    __builtin_memcpy(&v, p, sizeof(v));
    return v;
}

__attribute__((target("arch=+zknd")))
inline void prepare_decrypt(Keys& keys) {
    for (int r = 1; r < 10; ++r) {
        for (int i = 0; i < 16; i += 8) {
            auto* half = static_cast<uint8_t*>(__builtin_assume_aligned(keys.k[r] + i, 8));
            const uint64_t key = __builtin_riscv_aes64im(load_half(half));
            __builtin_memcpy(half, &key, sizeof(key));
        }
    }
}

template<bool Decrypt>
__attribute__((target("arch=+zkne,+zknd")))
void block_hw(const Keys& ks, const uint8_t* in, uint8_t* out) {
    // Only the key schedules are aligned, the blocks may start at any byte.
    uint64_t lo = load_half(in) ^ load_half(ks.k[0]);
    uint64_t hi = load_half(in + 8) ^ load_half(ks.k[0] + 8);
    // The same instruction with reversed operands computes the upper half.
    for (int r = 1; r < 10; ++r) {
        uint64_t l, h;
        if constexpr (Decrypt) {
            l = __builtin_riscv_aes64dsm(lo, hi);
            h = __builtin_riscv_aes64dsm(hi, lo);
        } else {
            l = __builtin_riscv_aes64esm(lo, hi);
            h = __builtin_riscv_aes64esm(hi, lo);
        }
        lo = l ^ load_half(ks.k[r]);
        hi = h ^ load_half(ks.k[r] + 8);
    }
    uint64_t l, h;
    if constexpr (Decrypt) {
        l = __builtin_riscv_aes64ds(lo, hi) ^ load_half(ks.k[10]);
        h = __builtin_riscv_aes64ds(hi, lo) ^ load_half(ks.k[10] + 8);
    } else {
        l = __builtin_riscv_aes64es(lo, hi) ^ load_half(ks.k[10]);
        h = __builtin_riscv_aes64es(hi, lo) ^ load_half(ks.k[10] + 8);
    }
    __builtin_memcpy(out, &l, 8);
    __builtin_memcpy(out + 8, &h, 8);
}
#endif

} // namespace aes

class Aes128 {
public:
    explicit Aes128(const uint8_t key[16], bool hardware = aes::cpu().encrypt) : hardware_(hardware) { aes::expand(keys_, key); }
    ~Aes128() { wipe(this, sizeof(*this)); }
    Aes128(const Aes128&) = delete;
    Aes128& operator=(const Aes128&) = delete;

    // One block; `out` may be `in`.
    void encrypt(const uint8_t in[kAesBlock], uint8_t out[kAesBlock]) const {
#if defined(CRYPTO_AES_HW)
        if (hardware_) return aes::block_hw<false>(keys_, in, out);
#endif
        uint8_t s[16], t[16];
        for (size_t i = 0; i < 16; ++i) s[i] = in[i] ^ keys_.k[0][i];
        for (size_t r = 1; r <= kAes128Rounds; ++r) {
            for (size_t i = 0; i < 16; ++i) t[i] = aes::kSbox[s[i * 5 % 16]]; // with ShiftRows
            for (size_t c = 0; c < 16 && r < kAes128Rounds; c += 4) {
                const uint8_t a = t[c], all = t[c] ^ t[c + 1] ^ t[c + 2] ^ t[c + 3];
                for (size_t i = 0; i < 4; ++i) t[c + i] ^= all ^ aes::xtime(t[c + i] ^ (i < 3 ? t[c + i + 1] : a));
            }
            for (size_t i = 0; i < 16; ++i) s[i] = t[i] ^ keys_.k[r][i];
        }
        __builtin_memcpy(out, s, 16);
    }

private:
    aes::Keys keys_;
    [[maybe_unused]] bool hardware_;
};

// Only key unwrapping needs the inverse cipher, the other modes encrypt in both directions.
class Aes128Decrypt {
public:
    explicit Aes128Decrypt(const uint8_t key[16], bool hardware = aes::cpu().decrypt) : hardware_(hardware) {
        aes::Keys forward;
        aes::expand(forward, key);
        for (size_t r = 0; r <= kAes128Rounds; ++r) __builtin_memcpy(keys_.k[r], forward.k[kAes128Rounds - r], 16);
        wipe(&forward, sizeof(forward));
#if defined(CRYPTO_AES_HW)
        if (hardware_) aes::prepare_decrypt(keys_);
#endif
    }
    ~Aes128Decrypt() { wipe(this, sizeof(*this)); }
    Aes128Decrypt(const Aes128Decrypt&) = delete;
    Aes128Decrypt& operator=(const Aes128Decrypt&) = delete;

    // One block; `out` may be `in`.
    void decrypt(const uint8_t in[kAesBlock], uint8_t out[kAesBlock]) const {
#if defined(CRYPTO_AES_HW)
        if (hardware_) return aes::block_hw<true>(keys_, in, out);
#endif
        uint8_t s[16], t[16];
        for (size_t i = 0; i < 16; ++i) s[i] = in[i] ^ keys_.k[0][i];
        for (size_t r = 1; r <= kAes128Rounds; ++r) {
            for (size_t i = 0; i < 16; ++i) t[i] = aes::kInvSbox[s[i * 13 % 16]] ^ keys_.k[r][i]; // with InvShiftRows
            for (size_t c = 0; c < 16 && r < kAes128Rounds; c += 4) {
                // MixColumns after adding 4 * (a0 ^ a2) and 4 * (a1 ^ a3) is its inverse.
                const uint8_t u = aes::xtime(aes::xtime(t[c] ^ t[c + 2])), v = aes::xtime(aes::xtime(t[c + 1] ^ t[c + 3]));
                t[c] ^= u, t[c + 2] ^= u, t[c + 1] ^= v, t[c + 3] ^= v;
                const uint8_t a = t[c], all = t[c] ^ t[c + 1] ^ t[c + 2] ^ t[c + 3];
                for (size_t i = 0; i < 4; ++i) t[c + i] ^= all ^ aes::xtime(t[c + i] ^ (i < 3 ? t[c + i + 1] : a));
            }
            __builtin_memcpy(s, t, 16);
        }
        __builtin_memcpy(out, s, 16);
    }

private:
    aes::Keys keys_;
    [[maybe_unused]] bool hardware_;
};

} // namespace crypto
