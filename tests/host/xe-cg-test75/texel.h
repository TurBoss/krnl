// Texel conversions of every colour format as callbacks of eusim.h, from the software pipeline (host test only)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/util/sw_fmt.h"

#include <cstring>
#include <functional>

struct Conv {
    uint32_t bytes = 0;
    std::function<void(const uint8_t*, uint32_t[4])> load;
    std::function<void(const uint32_t[4], uint8_t*)> store;
};
template <gpu::pipe::PipeFmt F> static Conv conv_of() {
    using P = gpu::sw::Px<F>;
    Conv c;
    c.bytes = P::kBytes;
    if constexpr (gpu::sw::px_int<F>()) {
        c.load = [](const uint8_t* p, uint32_t o[4]) { P::unpack_i(p, o); };
        c.store = [](const uint32_t i[4], uint8_t* p) { P::pack_i(i, p); };
    } else {
        c.load = [](const uint8_t* p, uint32_t o[4]) {
            float f[4];
            P::unpack(p, f);
            std::memcpy(o, f, 16);
        };
        c.store = [](const uint32_t i[4], uint8_t* p) {
            float f[4];
            std::memcpy(f, i, 16);
            P::pack(f, p);
        };
    }
    return c;
}
static Conv conv(gpu::pipe::PipeFmt f) {
    switch (f) {
#define X(n) \
    case gpu::pipe::PipeFmt::n: return conv_of<gpu::pipe::PipeFmt::n>();
        SW_COLOR_FORMATS(X)
#undef X
    default: return {};
    }
}
