// Part of scripts/test-crypto.cc: random inputs compared with OpenSSL, and the speed of both
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>
#include <openssl/thread.h>

#include <chrono>
#include <thread>
#include <vector>

namespace openssl {

using Bytes = std::vector<uint8_t>;

inline Bytes random(size_t n) {
    Bytes b(n);
    if (RAND_bytes(b.data(), static_cast<int>(n)) != 1) abort();
    return b;
}
inline size_t pick(size_t most) {
    uint32_t v;
    memcpy(&v, random(4).data(), 4);
    return v % (most + 1);
}

template <class H> bool same_hash(const EVP_MD* md) {
    const Bytes in = random(pick(700)), key = random(1 + pick(200));
    uint8_t want[EVP_MAX_MD_SIZE], have[H::kHash], long_key[150], want_key[150];
    EVP_Digest(in.data(), in.size(), want, nullptr, md, nullptr);
    H().update(in.data(), in.size()).final(have);
    const uint32_t rounds = 1 + static_cast<uint32_t>(pick(20));
    crypto::pbkdf2<H>(long_key, sizeof(long_key), key.data(), key.size(), in.data(), in.size(), rounds);
    PKCS5_PBKDF2_HMAC(reinterpret_cast<const char*>(key.data()), static_cast<int>(key.size()), in.data(), static_cast<int>(in.size()),
                      static_cast<int>(rounds), md, sizeof(want_key), want_key);
    return !memcmp(want, have, sizeof(have)) && !memcmp(long_key, want_key, sizeof(want_key));
}

inline Bytes xts(const Bytes& key, const Bytes& in, size_t size, uint64_t number, bool encrypt) {
    Bytes out(in.size());
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    int n = 0;
    EVP_CipherInit_ex(c, key.size() == 32 ? EVP_aes_128_xts() : EVP_aes_256_xts(), nullptr, key.data(), nullptr, encrypt);
    for (size_t at = 0; at < in.size(); at += size) {
        uint8_t iv[16]{};
        abi::wr_le64(iv, number + at / 512);
        EVP_CipherInit_ex(c, nullptr, nullptr, nullptr, iv, encrypt);
        if (EVP_CipherUpdate(c, out.data() + at, &n, in.data() + at, static_cast<int>(size)) != 1) abort();
    }
    EVP_CIPHER_CTX_free(c);
    return out;
}

inline bool argon2(const crypto::Argon2& a, const Bytes& pass, const Bytes& salt, Bytes& out, unsigned threads) {
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, a.type == crypto::Argon2::kI ? "ARGON2I" : "ARGON2ID", nullptr);
    EVP_KDF_CTX* c = EVP_KDF_CTX_new(kdf);
    uint32_t passes = a.passes, memory = a.memory, lanes = a.lanes, workers = threads;
    OSSL_set_max_threads(nullptr, threads);
    OSSL_PARAM p[] = {OSSL_PARAM_octet_string(OSSL_KDF_PARAM_PASSWORD, const_cast<uint8_t*>(pass.data()), pass.size()),
                      OSSL_PARAM_octet_string(OSSL_KDF_PARAM_SALT, const_cast<uint8_t*>(salt.data()), salt.size()),
                      OSSL_PARAM_uint32(OSSL_KDF_PARAM_ITER, &passes), OSSL_PARAM_uint32(OSSL_KDF_PARAM_ARGON2_MEMCOST, &memory),
                      OSSL_PARAM_uint32(OSSL_KDF_PARAM_ARGON2_LANES, &lanes), OSSL_PARAM_uint32(OSSL_KDF_PARAM_THREADS, &workers), OSSL_PARAM_END};
    const bool ok = EVP_KDF_derive(c, out.data(), out.size(), p) == 1;
    EVP_KDF_CTX_free(c);
    EVP_KDF_free(kdf);
    return ok;
}

inline void compare() {
    int hashes = 0, sectors = 0, kdfs = 0;
    for (int i = 0; i < 300; ++i) {
        hashes += same_hash<crypto::Sha1>(EVP_sha1()) && same_hash<crypto::Sha256>(EVP_sha256()) && same_hash<crypto::Sha512>(EVP_sha512());
        const size_t size = size_t{512} << pick(3);
        const Bytes key = random(pick(1) ? 64 : 32), in = random(size * (1 + pick(5)));
        const bool hardware = pick(1) && crypto::aes::cpu().encrypt;
        uint64_t number;
        memcpy(&number, random(8).data(), 8);
        const crypto::AesXts x(key.data(), key.size(), {hardware, hardware});
        Bytes out(in.size()), back(in.size());
        x.encrypt(out.data(), in.data(), in.size(), size, number);
        x.decrypt(back.data(), in.data(), in.size(), size, number);
        sectors += out == xts(key, in, size, number, true) && back == xts(key, in, size, number, false);
    }
    for (int i = 0; i < 60; ++i) {
        const uint32_t lanes = 1 + static_cast<uint32_t>(pick(5));
        const crypto::Argon2 a{pick(1) ? crypto::Argon2::kI : crypto::Argon2::kId, 1 + static_cast<uint32_t>(pick(3)),
                               8 * lanes + static_cast<uint32_t>(pick(2000)), lanes};
        const Bytes pass = random(1 + pick(100)), salt = random(8 + pick(60));
        Bytes have(4 + pick(200)), want(have.size());
        std::vector<uint64_t> work(a.memory_bytes() / 8);
        a.derive(have.data(), static_cast<uint32_t>(have.size()), pass.data(), pass.size(), salt.data(), salt.size(), work.data());
        kdfs += argon2(a, pass, salt, want, 1) && have == want;
    }
    CHECK(hashes == 300);
    CHECK(sectors == 300);
    CHECK(kdfs == 60);
}

template <class F> double seconds(F f) {
    const auto start = std::chrono::steady_clock::now();
    f();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

inline int bench() {
    const Bytes key = random(64), in = random(1 << 20);
    Bytes out(in.size());
    auto rate = [&](const char* name, auto f) {
        double best = 1e9;
        for (int i = 0; i < 50; ++i) {
            const double s = seconds(f);
            if (s < best) best = s;
        }
        printf("%-34s %7.0f MB/s\n", name, static_cast<double>(in.size()) / best / 1e6);
    };
    const crypto::AesXts x(key.data(), 64), soft(key.data(), 64, {});
    for (size_t size : {512, 4096}) {
        printf("sectors of %zu bytes\n", size);
        rate("AES-256-XTS encrypt", [&] { x.encrypt(out.data(), in.data(), in.size(), size, 0); });
        rate("AES-256-XTS decrypt", [&] { x.decrypt(out.data(), in.data(), in.size(), size, 0); });
        rate("AES-256-XTS encrypt, OpenSSL", [&] { xts(key, in, size, 0, true); });
        rate("AES-256-XTS decrypt, OpenSSL", [&] { xts(key, in, size, 0, false); });
        rate("AES-256-XTS encrypt, no AES in CPU", [&] { soft.encrypt(out.data(), in.data(), in.size(), size, 0); });
        rate("AES-256-XTS decrypt, no AES in CPU", [&] { soft.decrypt(out.data(), in.data(), in.size(), size, 0); });
    }
    const crypto::Argon2 a{crypto::Argon2::kId, 4, 1 << 20, 4};
    const Bytes pass = random(20), salt = random(32);
    Bytes have(64), want(64);
    printf("Argon2id, 1 GiB, 4 passes, 4 lanes\n");
    std::vector<uint64_t> work(a.memory_bytes() / 8);
    printf("one thread   %.2f s\n", seconds([&] { a.derive(have.data(), 64, pass.data(), pass.size(), salt.data(), salt.size(), work.data()); }));
    printf("4 threads    %.2f s\n", seconds([&] {
        a.derive(have.data(), 64, pass.data(), pass.size(), salt.data(), salt.size(), work.data(), [](uint32_t n, auto&& f) {
            std::vector<std::thread> t;
            for (uint32_t i = 0; i < n; ++i) t.emplace_back([&f, i] { f(i); });
            for (auto& each : t) each.join();
        });
    }));
    printf("OpenSSL      %.2f s, 4 threads %.2f s\n", seconds([&] { argon2(a, pass, salt, want, 1); }), seconds([&] { argon2(a, pass, salt, want, 4); }));
    printf("%s\n", have == want ? "same key" : "DIFFERENT KEYS");
    return have != want;
}

} // namespace openssl
