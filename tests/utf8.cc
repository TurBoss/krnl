// Tests of include/abi/utf8.h and cp437.h, against iconv and wcwidth of the host
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
// c++ -std=c++20 -fsanitize=address,undefined -Iinclude tests/utf8.cc -o build/test-utf8 && build/test-utf8

#include "abi/cp437.h"
#include "abi/utf8.h"

#include <cstdio>
#include <iconv.h>
#include <random>
#include <string>

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static std::string convert(const char* to, const char* from, const std::string& in, bool& valid) {
    iconv_t cd = iconv_open(to, from);
    std::string out(in.size() * 4 + 16, '\0');
    char *src = const_cast<char*>(in.data()), *dst = out.data();
    size_t left = in.size(), room = out.size();
    valid = iconv(cd, &src, &left, &dst, &room) != size_t(-1) && left == 0;
    iconv_close(cd);
    out.resize(out.size() - room);
    return out;
}

int main() {
    std::mt19937 random(1);
    for (uint32_t c = 0; c <= 0x10FFFF; ++c) {
        if (c >= 0xD800 && c <= 0xDFFF) continue;
        char b[utf8::kMostBytes];
        const size_t n = utf8::encode(c, b);
        uint32_t got = 0, calls = 0;
        utf8::decode(b, n, [&](uint32_t d) { got = d, ++calls; });
        CHECK(calls == 1 && got == c && (n == 1) == (c < 0x80));
    }
    unsigned good = 0;
    for (int i = 0; i < 200000; ++i) { // half valid text, half damaged
        std::string s;
        for (unsigned n = random() % 6; n; --n) {
            char b[4];
            const uint32_t c = random() % (random() % 2 ? 0x800 : 0x110000);
            s.append(b, utf8::encode(c >= 0xD800 && c <= 0xDFFF ? 'x' : c, b));
        }
        if (!s.empty() && random() % 2) s[random() % s.size()] = static_cast<char>(random());
        bool valid = false;
        const std::string want = convert("UTF-16LE", "UTF-8", s, valid);
        std::string units;
        const bool ok = utf8::to_utf16(s.data(), s.size(), [&](uint16_t u) { units += static_cast<char>(u), units += static_cast<char>(u >> 8); });
        CHECK(ok == valid);
        if (!ok) continue;
        ++good;
        CHECK(units == want);
        std::string back;
        utf8::from_utf16(units.size() / 2, [&](size_t k) { return uint32_t(uint8_t(units[k * 2]) | uint8_t(units[k * 2 + 1]) << 8); },
                         [&](uint32_t c) { char b[4]; back.append(b, utf8::encode(c, b)); });
        CHECK(back == s);
        size_t steps = 0, at = 0;
        for (; at < s.size(); ++steps) at += utf8::next(s.data() + at, s.size() - at);
        CHECK(at == s.size());
        for (; at > 0; --steps) at -= utf8::last(s.data(), at);
        CHECK(steps == 0);
    }
    CHECK(good > 80000);
    uint32_t lone = 0;
    utf8::from_utf16(3, [](size_t k) { return uint32_t{k == 1 ? 'a' : 0xD800u}; }, [&](uint32_t c) { lone += c == utf8::kInvalid; });
    CHECK(lone == 2);

    const std::string text = "aäa\u0308\u0301日😀e";
    CHECK(utf8::columns(text.data(), text.size()) == 8);
    const size_t sizes[] = {1, 2, 5, 3, 4, 1};
    size_t at = 0;
    for (size_t n : sizes) {
        CHECK(utf8::next(text.data() + at, text.size() - at) == n);
        at += n;
    }
    for (size_t i = 6; i-- > 0; at -= sizes[i]) CHECK(utf8::last(text.data(), at) == sizes[i]);
    CHECK(utf8::width('a') == 1 && utf8::width(0x200B) == 0 && utf8::width(0xE9) == 1 && utf8::width(0xFF21) == 2 && utf8::width(0x2500) == 1);
    CHECK(utf8::is_control(0x9B) && utf8::is_control(0x7F) && !utf8::is_control(0xA0) && !utf8::is_control(' '));

    for (unsigned i = 128; i < 256; ++i) {
        bool valid = false;
        const std::string want = convert("UTF-8", "CP437", std::string(1, static_cast<char>(i)), valid);
        char b[4];
        CHECK(valid && want == std::string(b, utf8::encode(cp437::decode(static_cast<uint8_t>(i)), b)));
        CHECK(cp437::encode(cp437::decode(static_cast<uint8_t>(i))) == i);
    }
    CHECK(cp437::encode(0x20AC) == 0);
    puts("UTF-8 tests passed");
}
