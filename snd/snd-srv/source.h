// What the mixer of a card can hear
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace snd {

class Source {
public:
    bool playing = false; // by an output that mixes it
    // The format of the sum, before mix()
    virtual bool begin(uint32_t rate, uint32_t channels) = 0;
    // Adds up to `frames` frames to a sum; false once it has ended, or waits for more to play
    virtual bool mix(int32_t* sum, size_t frames, uint32_t gain) = 0;

protected:
    ~Source() = default;
};

} // namespace snd
