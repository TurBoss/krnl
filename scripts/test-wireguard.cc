// Host unit test for the WireGuard cryptography (RFC 7539/8439, 7693, 7748 vectors) and protocol core
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Build & run:
//   mkdir -p objs && g++ -std=c++20 -O2 -Wall -Wextra -Werror -Iinclude -Inet scripts/test-wireguard.cc net/net-srv/noise.cc -o objs/test-wireguard && objs/test-wireguard

#include <stdio.h>
#include <string.h>

#include "crypto/key_text.h"
#include "net-srv/noise.h"

namespace {

using namespace net::wg;

int g_failed = 0, g_passed = 0;

#define CHECK(cond) \
    do { \
        if (cond) ++g_passed; \
        else ++g_failed, printf("FAIL line %d: %s\n", __LINE__, #cond); \
    } while (0)

struct Hex { // bytes of a hexadecimal string
    uint8_t b[256]{};
    size_t n = 0;
    Hex(const char* s) {
        auto digit = [](char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; };
        for (; *s; s += 2) {
            while (*s == ' ') ++s;
            if (!*s) break;
            b[n++] = static_cast<uint8_t>(digit(s[0]) << 4 | digit(s[1]));
        }
    }
    bool is(const void* p) const { return !memcmp(p, b, n); }
};

void sequence(uint8_t* p, size_t n, uint8_t from = 0) {
    for (size_t i = 0; i < n; ++i) p[i] = static_cast<uint8_t>(from + i);
}

constexpr char kSunscreen[] = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";

void test_chacha() {
    uint8_t key[32], out[64];
    sequence(key, 32);
    // RFC 8439 2.3.2
    uint32_t s[16];
    crypto::chacha20_state(s, key);
    s[12] = 1, s[13] = 0x09000000u, s[14] = 0x4A000000u, s[15] = 0;
    crypto::chacha20_block(s, out);
    CHECK(Hex("10f1e7e4d13b5915500fdd1fa32071c4c7d1f4c733c068030422aa9ac3d46c4ed2826446079faa0914c2d705d98b02a2b5129cd1de164eb9cbd083e8a2503c4e").is(out));
    // draft-irtf-cfrg-xchacha 2.2.1
    crypto::hchacha20(key, Hex("000000090000004a0000000031415927").b, out);
    CHECK(Hex("82413b4227b27bfed30e42508a877d73a0f9e4d58a74a853c12ec41326d3ecdc").is(out));
    // Pieces of every length give the same stream, also across the end of four blocks.
    uint8_t whole[700]{}, part[700];
    const Hex nonce("000000000001020304050607");
    crypto::chacha20_xor(key, nonce.b, 7, whole, whole, sizeof(whole));
    bool same = true;
    for (size_t n = 0; n <= sizeof(part); ++n) {
        memset(part, 0, sizeof(part));
        crypto::chacha20_xor(key, nonce.b, 7, part, part, n);
        same &= !memcmp(part, whole, n) && (n == sizeof(part) || !part[n]);
    }
    CHECK(same);
}

void test_poly1305() {
    auto tag_is = [](const Hex& key, const void* data, size_t n, const Hex& tag) {
        bool ok = true;
        for (size_t cut = 0; cut <= n; ++cut) {
            uint8_t t[16];
            crypto::Poly1305 p(key.b);
            p.update(static_cast<const uint8_t*>(data), cut);
            p.update(static_cast<const uint8_t*>(data) + cut, n - cut);
            p.final(t);
            ok &= tag.is(t);
        }
        return ok;
    };
    // RFC 8439 2.5.2, and the carries of A.3
    CHECK(tag_is("85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b", "Cryptographic Forum Research Group", 34, "a8061dc1305136c6c22b8baf0c0127a9"));
    const Hex ones("ffffffffffffffffffffffffffffffff"), two("0200000000000000000000000000000000000000000000000000000000000000"), one("0100000000000000000000000000000000000000000000000000000000000000");
    CHECK(tag_is(two, ones.b, 16, "03000000000000000000000000000000"));
    CHECK(tag_is("02000000000000000000000000000000ffffffffffffffffffffffffffffffff", Hex("02000000000000000000000000000000").b, 16, "03000000000000000000000000000000"));
    const Hex a("fffffffffffffffffffffffffffffffff0ffffffffffffffffffffffffffffff11000000000000000000000000000000");
    CHECK(tag_is(one, a.b, a.n, "05000000000000000000000000000000"));
    const Hex b("fffffffffffffffffffffffffffffffffbfefefefefefefefefefefefefefefe01010101010101010101010101010101");
    CHECK(tag_is(one, b.b, b.n, "00000000000000000000000000000000"));
    CHECK(tag_is(two, Hex("fdffffffffffffffffffffffffffffff").b, 16, "faffffffffffffffffffffffffffffff"));
}

void test_aead() {
    uint8_t key[32], out[256], back[256];
    sequence(key, 32, 0x80);
    const Hex aad("50515253c0c1c2c3c4c5c6c7"), nonce("070000004041424344454647");
    const size_t n = sizeof(kSunscreen) - 1;
    auto* text = reinterpret_cast<const uint8_t*>(kSunscreen);
    crypto::aead_seal(out, key, nonce.b, aad.b, aad.n, text, n); // RFC 8439 2.8.2
    CHECK(Hex("d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6").is(out));
    CHECK(Hex("1ae10b594f09e26a7e902ecbd0600691").is(out + n));
    CHECK(crypto::aead_open(back, key, nonce.b, aad.b, aad.n, out, n + 16) && !memcmp(back, text, n));
    bool refused = true;
    for (size_t i = 0; i < 8 * (n + 16); ++i) {
        out[i / 8] ^= static_cast<uint8_t>(1u << (i % 8));
        refused &= !crypto::aead_open(back, key, nonce.b, aad.b, aad.n, out, n + 16);
        out[i / 8] ^= static_cast<uint8_t>(1u << (i % 8));
    }
    CHECK(refused);
    CHECK(!crypto::aead_open(back, key, nonce.b, aad.b, aad.n - 1, out, n + 16));
    CHECK(!crypto::aead_open(back, key, nonce.b, aad.b, aad.n, out, 15));
    uint8_t xnonce[24];
    sequence(xnonce, 24, 0x40);
    crypto::xaead_seal(out, key, xnonce, aad.b, aad.n, text, n); // draft-irtf-cfrg-xchacha A.3.1
    CHECK(Hex("bd6d179d3e83d43b9576579493c0e939572a1700252bfaccbed2902c21396cbb").is(out));
    CHECK(Hex("c0875924c1c7987947deafd8780acf49").is(out + n));
    CHECK(crypto::xaead_open(back, key, xnonce, aad.b, aad.n, out, n + 16) && !memcmp(back, text, n));
}

void test_blake2s() {
    uint8_t out[32];
    crypto::Blake2s().final(out);
    CHECK(Hex("69217a3079908094e11121d042354a7c1f55b6482ca1a51e1b250dfd1ed0eef9").is(out));
    crypto::Blake2s().update("abc", 3).final(out); // RFC 7693 appendix B
    CHECK(Hex("508c5e8c327c14e2e1a72ba34eeb452f37458b209ed63a294d999b4c86675982").is(out));
    // RFC 7693 appendix E: the hash of all hashes of these lengths, plain and keyed
    static constexpr size_t kOut[] = {16, 20, 28, 32}, kIn[] = {0, 3, 64, 65, 255, 1024};
    auto fill = [](uint8_t* p, size_t n, uint32_t seed) {
        uint32_t a = 0xDEAD4BADu * seed, b = 1;
        for (size_t i = 0; i < n; ++i) {
            const uint32_t t = a + b;
            a = b, b = t;
            p[i] = static_cast<uint8_t>(t >> 24);
        }
    };
    crypto::Blake2s all;
    for (const size_t o : kOut) {
        for (const size_t n : kIn) {
            uint8_t in[1024], key[32], md[32];
            fill(in, n, static_cast<uint32_t>(n));
            crypto::Blake2s(o).update(in, n).final(md);
            all.update(md, o);
            fill(key, o, static_cast<uint32_t>(o));
            crypto::Blake2s h(o, key, o);
            for (size_t i = 0; i < n; ++i) h.update(in + i, 1);
            h.final(md);
            all.update(md, o);
        }
    }
    all.final(out);
    CHECK(Hex("6a411f08ce25adcdfb02aba641451cec53c598b24f4fc787fbdc88797f4c1dfe").is(out));
}

void test_x25519() {
    uint8_t out[32];
    // RFC 7748 5.2
    CHECK(crypto::x25519(out, Hex("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4").b, Hex("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c").b));
    CHECK(Hex("c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552").is(out));
    CHECK(crypto::x25519(out, Hex("4b66e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba0d").b, Hex("e5210f12786811d3f4b7959d0538ae2c31dbe7106fc03c3efc4cd549c715a493").b));
    CHECK(Hex("95cbde9476e8907d7aade45cb4b873f88b595a68799fa152e6f8f7647aac7957").is(out));
    uint8_t k[32] = {9}, u[32] = {9};
    for (int i = 1; i <= 1000; ++i) {
        (void)crypto::x25519(out, k, u);
        memcpy(u, k, 32);
        memcpy(k, out, 32);
        if (i == 1) CHECK(Hex("422c8e7a6227d7bca1350b3e2bb7279f7897b87bb6854b783c60e80311ae3079").is(k));
    }
    CHECK(Hex("684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51").is(k));
    // Points of small order give zero: 0, 1, p - 1, p and p + 1
    const Hex p("edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f");
    for (int d = -1; d <= 1; ++d) {
        Hex q = p;
        q.b[0] = static_cast<uint8_t>(q.b[0] + d);
        CHECK(!crypto::x25519(out, k, q.b));
    }
    CHECK(!crypto::x25519(out, k, Hex("00").b) && !crypto::x25519(out, k, Hex("01").b));
}

struct Side {
    Identity me;
    Handshake hs;
    Macs macs;
    Session s;
    Side(uint8_t seed) {
        uint8_t key[32];
        sequence(key, 32, seed);
        CHECK(me.set(key));
    }
};

uint8_t g_eph = 1;
struct Eph {
    uint8_t b[32];
    Eph() { sequence(b, 32, g_eph += 7); }
};
struct Stamp {
    uint8_t b[12];
    Stamp(uint64_t s) { tai64n(b, s, 0); }
};

// A whole handshake that `a` begins; false where it stops.
bool shake(Side& a, Side& b, uint64_t time, const Side* target = nullptr) {
    uint8_t init[kInitiationSize], resp[kResponseSize];
    Opened o;
    if (!a.hs.initiate(a.me, Eph().b, Stamp(time).b, 0x11223344, init)) return false;
    a.macs.seal(init, sizeof(init), 0);
    const Side& to = target ? *target : b;
    if (!CookieJar::mac1_ok(to.me, init, sizeof(init)) || !open_initiation(to.me, init, &o) || memcmp(o.sender, a.me.pub, 32) || !b.hs.accept(init, o)) return false;
    if (!b.hs.respond(Eph().b, 0x55667788, resp)) return false;
    b.macs.seal(resp, sizeof(resp), 0);
    return CookieJar::mac1_ok(a.me, resp, sizeof(resp)) && b.hs.derive(&b.s, 0) && a.hs.finish(a.me, resp) && a.hs.derive(&a.s, 0);
}

void introduce(Side& a, Side& b) {
    a.hs.meet(a.me, b.me.pub), a.macs.meet(b.me.pub);
    b.hs.meet(b.me, a.me.pub), b.macs.meet(a.me.pub);
}

void test_handshake() {
    Side a(1), b(2), c(3);
    introduce(a, b);
    CHECK(shake(a, b, 100));
    CHECK(!memcmp(a.s.send, b.s.recv, 32) && !memcmp(a.s.recv, b.s.send, 32) && memcmp(a.s.send, a.s.recv, 32));
    CHECK(a.s.initiator && !b.s.initiator && a.s.local == b.s.remote && a.s.remote == b.s.local);
    CHECK(a.hs.phase == Phase::kNone && b.hs.phase == Phase::kNone);
    CHECK(!shake(a, b, 100)); // the same time again
    CHECK(!shake(a, b, 99));
    CHECK(shake(b, a, 1) && shake(a, b, 101));
    a.hs.psk[0] = 1; // only one side has the preshared key
    CHECK(!shake(a, b, 102));
    b.hs.psk[0] = 1;
    CHECK(shake(a, b, 103));
    a.hs.meet(a.me, c.me.pub), a.macs.meet(c.me.pub); // expects another key than that of b
    CHECK(!shake(a, b, 104));
    a.hs.meet(a.me, Hex("00").b);
    uint8_t init[kInitiationSize];
    CHECK(!a.hs.initiate(a.me, Eph().b, Stamp(1).b, 1, init));

    // A changed bit anywhere is found, and does no harm to the handshake that goes on.
    introduce(a, b);
    uint8_t resp[kResponseSize];
    CHECK(a.hs.initiate(a.me, Eph().b, Stamp(200).b, 1, init));
    a.macs.seal(init, sizeof(init), 0);
    bool refused = true;
    for (size_t i = 0; i < sizeof(init) - kMac; ++i) {
        init[i] ^= 1;
        refused &= !CookieJar::mac1_ok(b.me, init, sizeof(init));
        Opened o;
        if (i >= 8 && i < sizeof(init) - kMacs) refused &= !open_initiation(b.me, init, &o) || !b.hs.accept(init, o);
        init[i] ^= 1;
    }
    CHECK(refused);
    Opened o;
    CHECK(open_initiation(b.me, init, &o) && b.hs.accept(init, o) && b.hs.respond(Eph().b, 2, resp) && b.hs.derive(&b.s, 0));
    for (size_t i = 8; i < sizeof(resp) - kMacs; ++i) {
        resp[i] ^= 1;
        refused &= !a.hs.finish(a.me, resp);
        resp[i] ^= 1;
    }
    CHECK(refused);
    CHECK(a.hs.finish(a.me, resp) && a.hs.derive(&a.s, 0) && !memcmp(a.s.send, b.s.recv, 32));
    CHECK(!a.hs.finish(a.me, resp)); // twice
    CHECK(!b.hs.accept(init, o));
}

void test_data() {
    Side a(1), b(2);
    introduce(a, b);
    CHECK(shake(a, b, 1));
    uint8_t packet[1500], msg[1600], back[1600];
    sequence(packet, sizeof(packet));
    bool ok = true;
    for (size_t n = 0; n < sizeof(packet); ++n) {
        const size_t size = a.s.seal(msg, packet, n, 1420), pad = (n + 15) / 16 * 16;
        ok &= b.s.open(back, msg, size) && !memcmp(back, packet, n) && size == 32 + (pad <= 1420 ? pad : n < 1420 ? 1420 : n);
        ok &= !b.s.open(back, msg, size); // replayed
        ok &= !a.s.open(back, msg, size); // in the wrong direction
    }
    CHECK(ok);
    CHECK(!b.s.open(back, msg, 31));
    a.s.sent = kRejectAfterMessages - 1;
    a.s.seal(msg, packet, 1, 1420);
    CHECK(b.s.open(back, msg, 48));
    a.s.seal(msg, packet, 1, 1420);
    CHECK(!b.s.open(back, msg, 48));

    // A wrong tag must not move the window.
    Side c(4), d(5);
    introduce(c, d);
    CHECK(shake(c, d, 1));
    c.s.seal(msg, packet, 20, 1420);
    c.s.sent = 1u << 20;
    uint8_t far[128];
    c.s.seal(far, packet, 20, 1420);
    far[40] ^= 1;
    CHECK(!d.s.open(back, far, 64) && d.s.open(back, msg, 64));
}

void test_replay() {
    Replay r;
    constexpr uint64_t kSize = kReplayBits - 32;
    CHECK(r.take(0) && !r.take(0) && r.take(1) && !r.take(1) && r.take(9) && r.take(8) && r.take(7) && !r.take(7) && !r.take(8));
    CHECK(r.take(kSize) && r.take(kSize - 1) && !r.take(0) && r.take(2) && !r.take(2));
    CHECK(r.take(kSize + 16) && !r.take(3) && !r.take(16 - 1) && r.take(16));
    CHECK(r.take(100 * kSize) && !r.take(kSize + 16) && r.take(99 * kSize) && !r.take(99 * kSize - 1));
    Replay back; // in reverse, all of them once
    bool ok = true;
    for (uint64_t i = kSize + 1; i-- > 0;) ok &= back.take(i);
    for (uint64_t i = 0; i <= kSize; ++i) ok &= !back.take(i);
    CHECK(ok);
    // Against a plain list of what was seen
    static bool seen[200000];
    Replay z;
    uint64_t top = 0;
    uint32_t x = 1;
    for (int i = 0; i < 150000; ++i) {
        x ^= x << 13, x ^= x >> 17, x ^= x << 5;
        const uint64_t n = (x % 7 ? static_cast<uint64_t>(i) : static_cast<uint64_t>(i) + x % 20000) % 200000;
        if (n > top) top = n;
        ok &= z.take(n) == (!seen[n] && top - n <= kSize);
        if (top - n <= kSize) seen[n] = true;
    }
    CHECK(ok);
}

void test_cookies() {
    Side a(1), b(2);
    introduce(a, b);
    const uint8_t from[6] = {10, 0, 0, 1, 1, 2}, other[6] = {10, 0, 0, 1, 1, 3};
    uint8_t init[kInitiationSize], reply[kCookieSize];
    CookieJar jar;
    CHECK(jar.stale(0));
    jar.renew(Eph().b, 1000);
    CHECK(!jar.stale(1000) && !jar.stale(1000 + kCookieMs - 1) && jar.stale(1000 + kCookieMs));
    CHECK(a.hs.initiate(a.me, Eph().b, Stamp(1).b, 77, init));
    a.macs.seal(init, sizeof(init), 1000);
    CHECK(CookieJar::mac1_ok(b.me, init, sizeof(init)) && !jar.mac2_ok(init, sizeof(init), from, 6, 1000));
    jar.reply(b.me, reply, init, sizeof(init), Hex("000102030405060708090a0b0c0d0e0f1011121314151617").b, from, 6);
    CHECK(reply[0] == kCookieReply && abi::rd_le32(reply + 4) == 77);
    reply[40] ^= 1;
    CHECK(!a.macs.take_cookie(reply, 1000));
    reply[40] ^= 1;
    CHECK(a.macs.take_cookie(reply, 1000) && !a.macs.take_cookie(reply, 1000));
    CHECK(a.hs.initiate(a.me, Eph().b, Stamp(2).b, 78, init));
    a.macs.seal(init, sizeof(init), 2000);
    CHECK(jar.mac2_ok(init, sizeof(init), from, 6, 2000) && !jar.mac2_ok(init, sizeof(init), other, 6, 2000));
    CHECK(!jar.mac2_ok(init, sizeof(init), from, 6, 1000 + kCookieMs));
    a.macs.seal(init, sizeof(init), 1000 + kCookieMs); // too old to be sent
    static constexpr uint8_t kNone[kMac]{};
    CHECK(!memcmp(init + sizeof(init) - kMac, kNone, kMac));
}

void test_key_text() {
    uint8_t key[32], back[32];
    char text[crypto::kKeyText];
    bool ok = true;
    for (int i = 0; i < 256; ++i) {
        for (size_t k = 0; k < 32; ++k) key[k] = static_cast<uint8_t>(i * 7 + static_cast<int>(k) * i);
        crypto::key_to_text(text, key);
        ok &= crypto::key_from_text(back, text, sizeof(text)) && !memcmp(key, back, 32);
        text[i % 43] = "*-_=\n\0@[`{:"[i % 12];
        ok &= !crypto::key_from_text(back, text, sizeof(text));
    }
    CHECK(ok);
    sequence(key, 32);
    crypto::key_to_text(text, key);
    CHECK(!memcmp(text, "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=", 44));
    CHECK(!crypto::key_from_text(back, "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh9=", 44)); // bits after the end
    CHECK(!crypto::key_from_text(back, text, 43));
}

} // namespace

int main() {
    test_key_text();
    test_chacha();
    test_poly1305();
    test_aead();
    test_blake2s();
    test_x25519();
    test_handshake();
    test_data();
    test_replay();
    test_cookies();
    printf("%d checks passed, %d failed\n", g_passed, g_failed);
    return g_failed != 0;
}
