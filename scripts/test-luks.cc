// Host test of the LUKS headers in user/common/luks.h, driven by scripts/test-luks.sh
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <random>
#include <string>
#include <vector>

#include "common/luks.h"

namespace usr { // the heap of the host
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr

namespace {

using Bytes = std::vector<uint8_t>;

Bytes load_file(const char* path) {
    Bytes b;
    FILE* f = fopen(path, "rb");
    if (!f) perror(path), exit(2);
    for (int c; (c = getc(f)) != EOF;) b.push_back(static_cast<uint8_t>(c));
    fclose(f);
    return b;
}
void save_file(const char* path, const Bytes& b) {
    FILE* f = fopen(path, "wb");
    if (!f || fwrite(b.data(), 1, b.size(), f) != b.size() || fclose(f)) perror(path), exit(2);
}

auto reader(const Bytes& image) {
    return [&image](uint64_t at, void* to, size_t n) {
        if (at > image.size() || n > image.size() - at) return false;
        memcpy(to, image.data() + at, n);
        return true;
    };
}

bool argon2(const crypto::Argon2& a, uint8_t* out, uint32_t len, const void* pass, size_t pass_len, const void* salt, size_t salt_len) {
    std::vector<uint64_t> work(a.memory_bytes() / 8);
    a.derive(out, len, pass, pass_len, salt, salt_len, work.data());
    return true;
}

bool set(luks::Secret& s, const Bytes& b) {
    if (!s.resize(b.size())) return false;
    std::copy(b.begin(), b.end(), s.data());
    return true;
}

// Finds the key and compares it with that of cryptsetup; the slot has to be `slot`, and -1 stands for a wrong passphrase.
int open(const Bytes& image, const Bytes& pass, const Bytes& key, int slot) {
    luks::Volume v;
    if (!luks::load(reader(image), v) || v.refused()) return printf("%s\n", v.problem.data()), 1;
    luks::Secret p, k;
    set(p, pass);
    int found = -1;
    for (const luks::Slot& s : v.slots)
        if (!s.problem && found < 0 && luks::unlock(reader(image), v, s, p, k, argon2) == luks::Unlock::kOk) found = static_cast<int>(s.number);
    if (found != slot) return printf("slot %d instead of %d\n", found, slot), 1;
    if (found >= 0 && (k.size() != key.size() || memcmp(k.data(), key.data(), k.size()))) return printf("another key\n"), 1;
    printf("ok: version %u, %zu slots, data at %llu, sectors of %u, %s\n", v.version, v.slots.size(), static_cast<unsigned long long>(v.offset), v.sector_size,
           v.other_copy ? "both headers" : "one header");
    return 0;
}

// The data with OpenSSL and the key of cryptsetup, without any of our code
int crypt(const char* in, const char* out, const Bytes& key, bool encrypt, size_t sector) {
    Bytes b = load_file(in), r(b.size());
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    EVP_CipherInit_ex(c, key.size() == 32 ? EVP_aes_128_xts() : EVP_aes_256_xts(), nullptr, key.data(), nullptr, encrypt);
    for (size_t at = 0; at + sector <= b.size(); at += sector) {
        uint8_t iv[16]{};
        for (size_t i = 0; i < 8; ++i) iv[i] = static_cast<uint8_t>(uint64_t{at / 512} >> (8 * i));
        int n = 0;
        if (EVP_CipherInit_ex(c, nullptr, nullptr, nullptr, iv, encrypt) != 1 || EVP_CipherUpdate(c, r.data() + at, &n, b.data() + at, static_cast<int>(sector)) != 1) return 1;
    }
    EVP_CIPHER_CTX_free(c);
    save_file(out, r);
    return 0;
}

int create(const char* path, const Bytes& pass, uint32_t sector) {
    Bytes image = load_file(path);
    std::random_device device;
    luks::Secret p;
    set(p, pass);
    const char* error = luks::create(
        [&](uint64_t at, const void* from, size_t n) { return at + n <= image.size() && memcpy(image.data() + at, from, n); },
        [&](uint8_t* to, size_t n) { return std::generate_n(to, n, [&] { return static_cast<uint8_t>(device()); }), true; }, sector,
        luks::Costs{4, 32768, 2, 1000}, p, argon2);
    if (error) return printf("%s\n", error), 1;
    save_file(path, image);
    return 0;
}

// Damaged headers with right checksums must be refused or give values within bounds.
int fuzz(const Bytes& image, int rounds) {
    std::mt19937 r(static_cast<uint32_t>(rounds));
    const auto pick = [&](size_t n) { return static_cast<size_t>(r() % n); };
    const Bytes good(image.begin(), image.begin() + 32768);
    const bool second = good[7] == 2;
    int accepted = 0;
    for (int i = 0; i < rounds; ++i) {
        Bytes h = good;
        std::string json(reinterpret_cast<const char*>(h.data()) + 4096);
        for (size_t n = 1 + pick(4); n > 0; --n) {
            if (!second || pick(8) == 0) {
                h[pick(second ? 512 : 592)] = static_cast<uint8_t>(r());
                continue;
            }
            if (json.empty()) break;
            const size_t at = pick(json.size()), len = 1 + pick(std::min<size_t>(json.size() - at, 40));
            static constexpr char kLikely[] = "{}[]\":,\\0123456789-eE.u \x01\xff";
            switch (pick(6)) {
            case 0: json[at] = kLikely[pick(sizeof(kLikely))]; break;
            case 1: json.erase(at, len); break;
            case 2: json.insert(pick(json.size()), json.substr(at, len)); break;
            case 3: json[at] = static_cast<char>(r()); break;
            case 4: json.insert(at, pick(20000), "[{\"9"[pick(4)]); break;
            default:
                if (const size_t d = json.find_first_of("0123456789", at); d != std::string::npos) json.insert(d, std::to_string(r() * uint64_t{r()}));
            }
        }
        if (second) {
            const size_t room = pick(50) ? 12287 : 12288; // also without an end
            json.resize(std::min(json.size(), room));
            std::fill(h.begin() + 4096, h.begin() + 16384, 0);
            std::copy(json.begin(), json.end(), h.begin() + 4096);
            std::fill(h.begin() + 16384, h.end(), 0);
            uint8_t sum[64];
            Bytes copy(h.begin(), h.begin() + 16384);
            if (luks::checksum(luks::Hash::kSha256, copy.data(), copy.size(), sum)) memcpy(h.data() + 448, sum, sizeof(sum));
        }
        luks::Volume v;
        const bool ok = luks::load(reader(h), v);
        if (!ok && !v.refused()) return printf("no reason\n"), 1;
        if (!ok || v.refused()) continue;
        ++accepted;
        for (const luks::Slot& s : v.slots) {
            if (s.problem) continue;
            const uint64_t end = s.area + s.area_bytes();
            if (s.area < 1024 || end > v.offset || s.key_size != v.key_size || s.salt.at + s.salt.n > v.pool.size()) return printf("slot out of bounds\n"), 1;
        }
    }
    printf("ok: %d of %d damaged headers were still good\n", accepted, rounds);
    return 0;
}

int json() {
    static constexpr const char* kGood[] = {"{}", " [ ] ", "0", "-1.5e+3", "\"\\u0041\\/\"", "[1,[2,[]],{\"a\":null}]", "{\"a\":{\"b\":[true,false]},\"c\":\"\"}"};
    static constexpr const char* kBad[] = {"", "{", "[1,]", "{\"a\":1,}", "{\"a\" 1}", "{a:1}", "01", "1.", "-", "+1", "1e", "\"\\x\"", "\"\\u12g4\"", "\"a\nb\"", "[1 2]", "[1]]",
                                           "{}{}", "nul", "\"", "\"\\", "\"\\u12", "[}", "{\"a\"}", "{,}", "[,1]", "1 1", "{1:2}"};
    int bad = 0;
    usr::Json j;
    for (const char* s : kGood) if (!j.parse(s, strlen(s))) ++bad, printf("refused %s\n", s);
    for (const char* s : kBad) if (j.parse(s, strlen(s))) ++bad, printf("took %s\n", s);
    static constexpr char kText[] = "{\"a\":\"x\\/y\\u0041\",\"b\":18446744073709551615,\"c\":18446744073709551616,\"d\":[\"0\",\"1\"],\"e\":1,\"e\":2,\"f\":\"12\"}";
    uint64_t n = 0;
    const char one[] = "1";
    if (!j.parse(kText, sizeof(kText) - 1)) ++bad;
    const auto* root = j.root();
    const bool ok = j.is(j.get(root, "a"), "x/yA") && j.number(j.get(root, "b"), n) && n == ~uint64_t{0} && !j.number(j.get(root, "c"), n) &&
                    j.lists(j.get(root, "d"), one, one + 1) && !j.get(root, "e") && !j.get(root, "g") && j.number_text(j.get(root, "f"), n) && n == 12 && !j.number(j.get(root, "f"), n);
    if (!ok) ++bad, printf("wrong values\n");
    if (!bad) printf("ok: JSON\n");
    return bad != 0;
}

} // namespace

int main(int argc, char** argv) {
    const std::string what = argc > 1 ? argv[1] : "";
    if (what == "json") return json();
    if (what == "open" && argc == 6) return open(load_file(argv[2]), load_file(argv[3]), load_file(argv[4]), atoi(argv[5]));
    if (what == "fuzz" && argc == 4) return fuzz(load_file(argv[2]), atoi(argv[3]));
    if (what == "create" && argc == 5) return create(argv[2], load_file(argv[3]), static_cast<uint32_t>(atoi(argv[4])));
    if ((what == "encrypt" || what == "decrypt") && argc == 6) return crypt(argv[2], argv[3], load_file(argv[4]), what == "encrypt", static_cast<size_t>(atoi(argv[5])));
    if (what == "refuse" && argc == 3) {
        luks::Volume v;
        const bool ok = luks::load(reader(load_file(argv[2])), v);
        printf("%s: %s\n", ok ? "refused" : "damaged", v.refused() ? v.problem.data() : "not at all");
        return !v.refused();
    }
    fprintf(stderr, "usage: test-luks json | open <image> <pass> <key> <slot> | refuse <image> | create <image> <pass> <sector size> |\n"
                    "       encrypt|decrypt <in> <out> <key> <sector size> | fuzz <image> <rounds>\n");
    return 2;
}
