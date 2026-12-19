// 64-bit integer division that the compiler calls on 32-bit targets
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <stdint.h>

namespace {

uint64_t udivmod64(uint64_t n, uint64_t d, uint64_t* rem) {
    uint64_t q = 0, r = 0;
    if (d != 0) {
        for (int i = 63; i >= 0; --i) {
            r = (r << 1) | ((n >> i) & 1u);
            if (r >= d) {
                r -= d;
                q |= uint64_t{1} << i;
            }
        }
    }
    if (rem) *rem = r;
    return q;
}

uint64_t magnitude(int64_t v) { return v < 0 ? 0 - static_cast<uint64_t>(v) : static_cast<uint64_t>(v); }
int64_t with_sign(uint64_t v, bool neg) { return static_cast<int64_t>(neg ? 0 - v : v); }

} // namespace

extern "C" uint64_t __udivmoddi4(uint64_t a, uint64_t b, uint64_t* rem) { return udivmod64(a, b, rem); }

extern "C" uint64_t __udivdi3(uint64_t a, uint64_t b) { return udivmod64(a, b, nullptr); }

extern "C" uint64_t __umoddi3(uint64_t a, uint64_t b) {
    uint64_t r;
    udivmod64(a, b, &r);
    return r;
}

extern "C" int64_t __divmoddi4(int64_t a, int64_t b, int64_t* rem) {
    uint64_t r;
    const uint64_t q = udivmod64(magnitude(a), magnitude(b), &r);
    if (rem) *rem = with_sign(r, a < 0);
    return with_sign(q, (a < 0) != (b < 0));
}

extern "C" int64_t __divdi3(int64_t a, int64_t b) {
    return with_sign(udivmod64(magnitude(a), magnitude(b), nullptr), (a < 0) != (b < 0));
}

extern "C" int64_t __moddi3(int64_t a, int64_t b) {
    uint64_t r;
    udivmod64(magnitude(a), magnitude(b), &r);
    return with_sign(r, a < 0);
}
