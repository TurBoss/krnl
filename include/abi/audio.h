// Audio ABI: playback streams of /dev/snd/pcmC*D0p and register writes of /dev/snd/opl3
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace abi {

// Each open of /dev/snd/pcmC*D0p is a stream of its own. write() plays samples, interleaved and little-endian. A program can
// also put them into the ring of the stream itself. The hardware reads that ring where it can, else snd-srv mixes from it.
struct PcmParams {
    uint32_t rate;           // Hz, 48000 at first
    uint16_t channels, bits; // 2 and 16 at first; bits: 8 unsigned, 16, 24 in 3 bytes or 32 signed
};
inline constexpr uint32_t kPcmMinRate = 4000, kPcmMaxRate = 192000, kPcmMaxChannels = 32;

// File offsets of requests
inline constexpr uint64_t kPcmParams = uint64_t{1} << 60; // write PcmParams, before any samples -> its size; read PcmInfo: the ring is shared from then on
inline constexpr uint64_t kPcmStart = kPcmParams + 4096;  // write a byte of any value: the ring has samples, needed when !PcmRing::running

struct PcmInfo {
    PcmParams params;
    uint32_t shm_id; // PcmRing, and the samples kPcmRingData behind it
    uint32_t bytes;  // of samples: a multiple of a frame
    uint32_t wrap;   // positions count bytes modulo this multiple of `bytes`
    uint32_t lead;   // bytes; a position that is set anew goes this far ahead of a running stream
};
inline constexpr uint32_t kPcmRingData = 4096;

struct PcmRing {
    uint32_t written; // position behind the program's samples, set by the program
    uint32_t played;  // position up to which the ring is free again. It can pass `written` where the hardware runs on
    uint32_t running; // 0: the program tells with kPcmStart that it has written
    uint32_t waiting; // the program sets it to 1 before it waits for `played` to change (futex)
};

// What /dev/snd/opl3 takes besides text: each open has a chip of its own, the real one or an emulated one
struct OplWrite {
    uint8_t bank; // 0 or 1, or kOplLevel; text begins with a letter
    uint8_t reg, value, reserved;
    uint32_t at_us; // time of the write, from any start: the distances count
};
inline constexpr uint8_t kOplLevel = 2; // as a bank: `reg` is the volume of the left side and `value` that of the right, 255 at first

// /dev/snd/midi takes MIDI messages as a cable does. The first program has the real port, if there is one, and all others a
// General MIDI synthesizer.

} // namespace abi
