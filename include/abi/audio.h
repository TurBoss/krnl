// Audio subsystem ABI structures and PCM/mixer/sequencer opcodes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace abi {

enum class AudioFormat : uint32_t {
    kS16Le = 1, // Signed 16-bit little-endian interleaved PCM
};

struct AudioParams {
    uint32_t sample_rate; // e.g., 48000 or 44100 Hz
    uint16_t channels;    // 1 = mono, 2 = stereo
    uint16_t bits;        // 16
    uint32_t format;      // AudioFormat::kS16Le
};

// Standard Intel HDA PCI class/subclass
constexpr uint8_t kPciSubHda = 0x03u;

} // namespace abi
