// Positions in the ring of a stream, which count bytes modulo a multiple of its size
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/audio.h"

namespace usr {

struct RingSize {
    uint32_t bytes = 0, wrap = 0;

    static constexpr uint32_t kUnit = 128; // where descriptors of HDA may begin
    static RingSize of(uint32_t room, uint32_t frame) {
        RingSize s;
        s.bytes = room / (frame * kUnit) * (frame * kUnit);
        for (s.wrap = s.bytes; s.wrap <= (1u << 30);) s.wrap *= 2u;
        return s;
    }
    uint32_t add(uint32_t at, uint32_t n) const { return (at + n) % wrap; }
    // From one position to another, negative if it is behind
    int32_t distance(uint32_t from, uint32_t to) const {
        const uint32_t d = to >= from ? to - from : to + (wrap - from);
        return d < wrap / 2u ? static_cast<int32_t>(d) : -static_cast<int32_t>(wrap - d);
    }
    uint32_t offset(uint32_t at) const { return at % bytes; }
};

} // namespace usr
