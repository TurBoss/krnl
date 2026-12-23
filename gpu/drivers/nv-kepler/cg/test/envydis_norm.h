// envydis output of the Kepler host tests: instruction text, undecoded bits, the known benign ones per target
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdint>
#include <cstdlib>
#include <string>

namespace envy {

// Text after "address: word word" of one envydis line
inline std::string text(const std::string& line) {
    size_t at = line.find(':');
    if (at == std::string::npos) return line;
    ++at;
    for (int k = 0; k < 2; ++k) {
        while (at < line.size() && line[at] == ' ') ++at;
        while (at < line.size() && line[at] != ' ') ++at;
    }
    while (at < line.size() && line[at] == ' ') ++at;
    std::string t = line.substr(at);
    while (!t.empty() && t.back() == ' ') t.pop_back();
    return t;
}

// Mnemonic: first word after the predicate and the B / C target markers
inline std::string mnemonic(const std::string& t) {
    size_t at = 0;
    for (;;) {
        const size_t e = t.find(' ', at);
        const std::string w = t.substr(at, e == std::string::npos ? std::string::npos : e - at);
        if (e == std::string::npos || !(w.empty() || w == "not" || w == "B" || w == "C" || (w.size() > 2 && w[0] == '$' && w[1] == 'p')))
            return w;
        at = e + 1;
    }
}

// Undecoded bits of all "[unknown: lo hi]" groups
inline uint64_t unknown_bits(const std::string& t) {
    uint64_t m = 0;
    for (size_t at = 0; (at = t.find("[unknown: ", at)) != std::string::npos;) {
        at += 10;
        char* e = nullptr;
        const uint64_t lo = std::strtoull(t.c_str() + at, &e, 16);
        const uint64_t hi = std::strtoull(e, nullptr, 16);
        m |= lo | hi << 32;
    }
    return m;
}

// 0 decoded, 1 known benign, 2 not decoded. Benign on SM20 and SM30: unk39 of ld / st a[], the f2i saturate bit, the
// RZ second source of TMML (Mesa emitTEX writes it too)
inline int problem(const std::string& line, unsigned sm) {
    const std::string t = text(line);
    if (t.find("???") != std::string::npos || t.find("[incomplete]") != std::string::npos) return 2;
    const size_t u = t.find("[unknown");
    if (u == std::string::npos) return t.find("unk39") != std::string::npos ? 1 : 0;
    if (sm != 30 || t.find("[unknown", u + 1) != std::string::npos) return 2;
    const std::string x = t.substr(u);
    if (t.rfind("cvt", 0) == 0 && x == "[unknown: 00000020 00000000]") return 1;
    if (t.rfind("texquerylod", 0) == 0 && x == "[unknown: fc000000 00000000]") return 1;
    return 2;
}

// SM35 line of the instruction whose SM30 text is t30, same classes. envydis gk110 has no tld4, tmml and txd with
// offsets (sm35_enc_test checks those words); the benign bits are fields Mesa writes that envydis does not decode
inline int problem35(const std::string& line, const std::string& t30) {
    const std::string t = text(line), m30 = mnemonic(t30), m = mnemonic(t);
    // fmul32 ftz with a negative immediate: the gk110 table matches shr first (sm35_enc_test checks the word)
    if (m == "shr" && m30 == "mul" && t30.find(" ftz ") != std::string::npos && t30.find(" c") == std::string::npos) return 1;
    if (t.find("???") != std::string::npos)
        return m30 == "texgather" || m30 == "texquerylod" || m30 == "texgrad" ? 1 : 2;
    if (t.find("[incomplete]") != std::string::npos) return 2;
    const uint64_t u = unknown_bits(t);
    if (!u) return 0;
    static const struct {
        const char* m;
        uint64_t bits;
    } kBenign[] = {
        {"cvt", 1ull << 53},                                          // f2i saturate
        {"interp", 7ull << 50},                                       // ipa sat / centroid (Mesa emitINTERP)
        {"add", 1ull << 46},                                          // iadd.x immediate
        {"and", 1ull << 42}, {"or", 1ull << 42}, {"xor", 1ull << 42}, // lop immediate not a
        {"set", 1ull << 45},                                          // isetp and not pt
        {"tex", 1ull << 42},                                          // shadow
        {"texbar", 0x1full << 2},                                     // cc
        {"texfetch", 0x7full << 45},                                  // handle (Mesa emitTEX TLD)
        {"texgrad", 0x7full << 41},                                   // handle (TXD)
        {"texquery", 0x7full << 41},                                  // handle (TXQ)
        {"joinat", 0xfull << 18}, {"prebrk", 0xfull << 18}, {"precont", 0xfull << 18}, // predicate written as PT
        {"quadon", 0xfull << 18}, {"quadpop", 0xfull << 18},
    };
    for (const auto& b : kBenign)
        if (m == b.m) return u & ~b.bits ? 2 : 1;
    return 2;
}

} // namespace envy
