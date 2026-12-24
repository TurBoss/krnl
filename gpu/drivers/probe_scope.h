// The devices one gpu-srv instance drives, from its arguments
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/pci.h"

namespace fb {

inline constexpr uint32_t kAnyPci = ~0u;

// "pci=BB:SS.F" (also bare, with domain 0000): this PCI function only. "card=N": served as /dev/dri/cardN and /dev/fbN.
// "console": also platform displays, the firmware framebuffer, render add-ons and the headless fallback. No pci=: all.
struct ProbeScope {
    uint32_t bdf = kAnyPci;
    uint32_t card = 0;
    bool console = true;

    bool takes(uint32_t row_bdf) const { return bdf == kAnyPci || row_bdf == bdf; }
};

inline ProbeScope g_probe_scope{};

namespace scope_detail {

inline int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

inline bool hex_field(const char* s, size_t n, uint32_t& v) {
    v = 0;
    for (size_t i = 0; i < n; ++i) {
        const int d = hex_digit(s[i]);
        if (d < 0) return false;
        v = v << 4 | static_cast<uint32_t>(d);
    }
    return true;
}

// BB:SS.F or 0000:BB:SS.F; /dev/pci has no other PCI domain
inline bool parse_bdf(const char* s, size_t n, uint32_t& bdf) {
    uint32_t dom = 0, bus = 0, slot = 0, func = 0;
    if (n == 12) {
        if (s[4] != ':' || !hex_field(s, 4, dom) || dom != 0) return false;
        s += 5, n -= 5;
    }
    if (n != 7 || s[2] != ':' || s[5] != '.' || !hex_field(s, 2, bus) || !hex_field(s + 3, 2, slot) ||
        !hex_field(s + 6, 1, func) || slot > 31u || func > 7u)
        return false;
    bdf = abi::pci_encode_bdf(static_cast<uint8_t>(bus), static_cast<uint8_t>(slot), static_cast<uint8_t>(func));
    return true;
}

inline bool word_is(const char* w, size_t n, const char* key) {
    size_t i = 0;
    while (key[i] && i < n && w[i] == key[i]) ++i;
    return !key[i];
}

} // namespace scope_detail

// Words apart by blanks or NULs; others, such as the program name, are skipped. False for a malformed value.
inline bool parse_probe_scope(const char* s, size_t len, ProbeScope& out) {
    using namespace scope_detail;
    ProbeScope sc{};
    bool console = false;
    for (size_t i = 0; i < len;) {
        while (i < len && (s[i] == ' ' || s[i] == '\n' || s[i] == '\t' || s[i] == '\0')) ++i;
        const char* w = s + i;
        while (i < len && s[i] != ' ' && s[i] != '\n' && s[i] != '\t' && s[i] != '\0') ++i;
        const size_t n = static_cast<size_t>(s + i - w);
        if (!n) continue;
        if (word_is(w, n, "pci=")) {
            if (!parse_bdf(w + 4, n - 4, sc.bdf)) return false;
        } else if (word_is(w, n, "card=")) {
            uint32_t v = 0;
            if (n == 5 || n > 9) return false;
            for (size_t k = 5; k < n; ++k) {
                if (w[k] < '0' || w[k] > '9') return false;
                v = v * 10u + static_cast<uint32_t>(w[k] - '0');
            }
            sc.card = v;
        } else if (n == 7 && word_is(w, n, "console")) {
            console = true;
        } else if (((n == 7 && w[2] == ':') || (n == 12 && w[4] == ':')) && w[n - 2] == '.') {
            if (!parse_bdf(w, n, sc.bdf)) return false;
        }
    }
    sc.console = console || sc.bdf == kAnyPci;
    out = sc;
    return true;
}

} // namespace fb
