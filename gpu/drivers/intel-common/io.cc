// Intel GPU drivers: console log
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-common/io.h"

namespace fb::intel {

namespace {

size_t put_hex(char* out, size_t p, uint64_t v) {
    out[p++] = '0', out[p++] = 'x';
    int sh = 60;
    while (sh > 0 && !((v >> sh) & 0xf)) sh -= 4;
    for (; sh >= 0; sh -= 4) out[p++] = "0123456789abcdef"[(v >> sh) & 0xf];
    return p;
}

} // namespace

void Io::log(const char* a, uint64_t v, const char* b, uint64_t w) const {
    char m[192];
    size_t p = usr::append_str(m, 0, tag);
    p = usr::append_str(m, p, a);
    if (v != ~0ull) p = put_hex(m, p, v);
    if (b) p = usr::append_str(m, p, b);
    if (w != ~0ull) p = put_hex(m, p, w);
    m[p++] = '\n';
    sys.log(m, p);
}

bool Io::fail(const char* why) {
    status = why;
    log(why);
    return false;
}

} // namespace fb::intel
