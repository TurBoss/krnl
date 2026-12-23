// Host unit test for the shared hashes, HMAC, AES modes and RC4 in include/crypto (RFC and FIPS vectors)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Build & run:
//   mkdir -p objs && g++ -std=c++20 -O2 -Wall -Wextra -Werror -Iinclude scripts/test-crypto.cc -o objs/test-crypto && objs/test-crypto

#include <stdio.h>
#include <string.h>

#include "crypto/aes_modes.h"
#include "crypto/hmac.h"
#include "crypto/md4.h"
#include "crypto/md5.h"
#include "crypto/rc4.h"
#include "crypto/sha1.h"
#include "crypto/sha256.h"

namespace {

int g_failed = 0, g_passed = 0;

#define CHECK(cond) \
    do { \
        if (cond) ++g_passed; \
        else ++g_failed, printf("FAIL line %d: %s\n", __LINE__, #cond); \
    } while (0)

struct Hex { // bytes of a hexadecimal string
    uint8_t b[128]{};
    size_t n = 0;
    Hex(const char* s) {
        auto digit = [](char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; };
        for (; *s; s += 2) b[n++] = static_cast<uint8_t>(digit(s[0]) << 4 | digit(s[1]));
    }
    bool is(const void* p) const { return !memcmp(p, b, n); }
};

constexpr char kDigits[] = "12345678901234567890123456789012345678901234567890123456789012345678901234567890";
constexpr char kTwoBlocks[] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";

template <class H> bool hashes(const char* text, const char* want) {
    uint8_t out[H::kHash];
    H().update(text, strlen(text)).final(out);
    return Hex(want).is(out);
}

// Every length, and every place to split it, gives the same hash.
template <class H> bool splits() {
    uint8_t data[200], whole[H::kHash], part[H::kHash];
    for (size_t i = 0; i < sizeof(data); ++i) data[i] = static_cast<uint8_t>(i * 7);
    for (size_t n = 0; n <= sizeof(data); ++n) {
        H().update(data, n).final(whole);
        for (size_t at = 0; at <= n; ++at) {
            H().update(data, at).update(data + at, n - at).final(part);
            if (memcmp(whole, part, sizeof(whole))) return false;
        }
    }
    return true;
}

void test_hashes() {
    using namespace crypto;
    CHECK(hashes<Md4>("", "31d6cfe0d16ae931b73c59d7e0c089c0")); // RFC 1320 A.5
    CHECK(hashes<Md4>("abc", "a448017aaf21d8525fc10ae87aa6729d"));
    CHECK(hashes<Md4>(kDigits, "e33b4ddc9c38f2199c3e7b164fcc0536"));
    CHECK(hashes<Md5>("", "d41d8cd98f00b204e9800998ecf8427e")); // RFC 1321 A.5
    CHECK(hashes<Md5>("abc", "900150983cd24fb0d6963f7d28e17f72"));
    CHECK(hashes<Md5>(kDigits, "57edf4a22be3c955ac49da2e2107b67a"));
    CHECK(hashes<Sha1>("abc", "a9993e364706816aba3e25717850c26c9cd0d89d")); // FIPS 180
    CHECK(hashes<Sha1>(kTwoBlocks, "84983e441c3bd26ebaae4aa1f95129e5e54670f1"));
    CHECK(hashes<Sha256>("abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    CHECK(hashes<Sha256>(kTwoBlocks, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    CHECK(splits<Md4>());
    CHECK(splits<Md5>());
    CHECK(splits<Sha1>());
    CHECK(splits<Sha256>());
}

void test_hmac() {
    using namespace crypto;
    constexpr char kText[] = "what do ya want for nothing?", kLong[] = "Test Using Larger Than Block-Size Key - Hash Key First";
    uint8_t out[32], key[80];
    memset(key, 0xAA, sizeof(key));
    hmac<Md5>(out, "Jefe", 4, kText, 28); // RFC 2202
    CHECK(Hex("750c783e6ab0b503eaa86e310a5db738").is(out));
    hmac<Md5>(out, key, sizeof(key), kLong, sizeof(kLong) - 1);
    CHECK(Hex("6b1ab7fe4bd7bf8f0b62e6ce61b9d0cd").is(out));
    hmac<Sha1>(out, "Jefe", 4, kText, 28);
    CHECK(Hex("effcdf6ae5eb2fa2d27416d5f184df9c259a7c79").is(out));
    hmac<Sha1>(out, key, sizeof(key), kLong, sizeof(kLong) - 1);
    CHECK(Hex("aa4ae5e15272d00e95705637ce8a3b55ed402112").is(out));
    hmac<Sha256>(out, "Jefe", 4, kText, 28); // RFC 4231
    CHECK(Hex("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843").is(out));
    // IEEE 802.11i H.4: the key of a WPA passphrase
    pbkdf2<Sha1>(out, 32, "password", 8, "IEEE", 4, 4096);
    CHECK(Hex("f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e").is(out));
}

void test_aes(bool hardware) {
    using namespace crypto;
    const Hex key("2b7e151628aed2a6abf7158809cf4f3c"), plain("3243f6a8885a308d313198a2e0370734"); // FIPS 197 B
    const Hex coded("3925841d02dc09fbdc118597196a0b32");
    uint8_t buf[17], *b = buf + 1; // in place and not aligned
    const Aes128 aes(key.b, hardware);
    memcpy(b, plain.b, 16);
    aes.encrypt(b, b);
    CHECK(coded.is(b));
    Aes128Decrypt(key.b, hardware).decrypt(b, b);
    CHECK(plain.is(b));

    // RFC 4493 4: lengths of 0, 16, 40 and 64
    const Hex msg("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
                  "30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710");
    uint8_t tag[16];
    aes_cmac(tag, aes, nullptr, 0);
    CHECK(Hex("bb1d6929e95937287fa37d129b756746").is(tag));
    aes_cmac(tag, aes, msg.b, 16);
    CHECK(Hex("070a16b46b4d4144f79bdd9dd04a287c").is(tag));
    aes_cmac(tag, aes, msg.b, 40);
    CHECK(Hex("dfa66747de9ae63030ca32611497c827").is(tag));
    aes_cmac(tag, aes, msg.b, 64);
    CHECK(Hex("51f0bebf7e3b9d92fc49741779363cfe").is(tag));

    // RFC 3610 8, packet vector 1, with the sizes of CCMP
    const Hex packet("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e");
    const Hex sealed("588c979a61c663d2f066d0c2c0f989806d5f6b61dac38417"), nonce("00000003020100a0a1a2a3a4a5");
    const AesCcm<13, 8> ccm(Hex("c0c1c2c3c4c5c6c7c8c9cacbcccdcecf").b, hardware);
    uint8_t out[31];
    CHECK(ccm.seal(out, out + 23, nonce.b, packet.b, 8, packet.b + 8, 23));
    CHECK(!memcmp(out, sealed.b, 23) && !memcmp(out + 23, Hex("17e8d12cfdf926e0").b, 8));
    CHECK(ccm.open(out, out + 23, nonce.b, packet.b, 8, out, 23) && !memcmp(out, packet.b + 8, 23));
    CHECK(ccm.seal(out, out + 23, nonce.b, packet.b, 8, packet.b + 8, 23));
    out[5] ^= 1;
    CHECK(!ccm.open(out, out + 23, nonce.b, packet.b, 8, out, 23) && Hex("0000000000000000000000").is(out));
    CHECK(!ccm.seal(out, out, nonce.b, nullptr, 0, out, 0x10000)); // longer than two bytes can tell
}

void test_key_wrap() {
    const Hex kek("000102030405060708090a0b0c0d0e0f"), key("00112233445566778899aabbccddeeff"); // RFC 3394 4.1
    uint8_t out[24], back[16];
    CHECK(crypto::aes_key_wrap(out, kek.b, key.b, 2));
    CHECK(Hex("1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5").is(out));
    CHECK(crypto::aes_key_unwrap(back, kek.b, out, 2) && key.is(back));
    out[0] ^= 1;
    CHECK(!crypto::aes_key_unwrap(back, kek.b, out, 2));
}

void test_rc4() {
    const uint8_t key[5] = {1, 2, 3, 4, 5}; // RFC 6229
    uint8_t out[16]{};
    crypto::Rc4(key, 5).crypt(out, out, 16);
    CHECK(Hex("b2396305f03dc027ccc3524a0a1118a8").is(out));
    memset(out, 0, sizeof(out));
    crypto::Rc4 late(key, 5);
    late.skip(256);
    late.crypt(out, out, 16);
    CHECK(Hex("1cfcf62b03eddb641d77dfcf7f8d8c93").is(out));
}

} // namespace

int main() {
    test_hashes();
    test_hmac();
    test_aes(false);
    if (crypto::aes::cpu().encrypt) test_aes(true);
    else printf("test-crypto: no AES instructions, only the software cipher is tested\n");
    test_key_wrap();
    test_rc4();
    printf("test-crypto: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed != 0;
}
