// Bluetooth SBC (Subband Codec) Encoder (A2DP v1.3) for krnl
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace bt {

constexpr uint8_t kSbcSyncword = 0x9Cu;

enum class SbcMode : uint8_t {
    kMono        = 0,
    kDualChannel = 1,
    kStereo      = 2,
    kJointStereo = 3,
};

enum class SbcAlloc : uint8_t {
    kLoudness = 0,
    kSnr      = 1,
};

struct SbcConfig {
    uint32_t freq     = 44100; // 16000, 32000, 44100, 48000
    uint8_t  blocks   = 16;    // 4, 8, 12, 16
    uint8_t  subbands = 8;     // 4, 8
    SbcMode  mode     = SbcMode::kJointStereo;
    SbcAlloc alloc    = SbcAlloc::kLoudness;
    uint8_t  bitpool  = 53;    // 2..250 (default 53 for 44.1kHz, 51 for 48kHz)
};

// Returns true if all fields in cfg are valid per A2DP v1.3 Section 12.
bool sbc_config_valid(const SbcConfig& cfg);

// Number of audio channels (1 for Mono, 2 otherwise).
inline uint8_t sbc_channels(const SbcConfig& cfg) {
    return (cfg.mode == SbcMode::kMono) ? 1u : 2u;
}

// Number of PCM frames (per channel) consumed by one SBC frame (blocks * subbands).
inline size_t sbc_pcm_frames_per_sbc_frame(const SbcConfig& cfg) {
    return static_cast<size_t>(cfg.blocks) * static_cast<size_t>(cfg.subbands);
}

// Exact encoded SBC frame size in bytes per A2DP v1.3 Section 12.9 (0 if invalid).
size_t sbc_frame_length(const SbcConfig& cfg);

// Freestanding fixed-point integer SBC encoder (no FPU/MMX/SSE required).
class SbcEncoder {
public:
    SbcEncoder() = default;

    bool init(const SbcConfig& cfg);
    void reset();

    bool is_initialized() const { return initialized_; }
    const SbcConfig& config() const { return cfg_; }
    size_t frame_length() const { return frame_len_; }
    size_t pcm_frames_per_frame() const { return sbc_pcm_frames_per_sbc_frame(cfg_); }

    // Encodes `blocks * subbands` interleaved 16-bit signed PCM frames
    // (mono: 1 sample/frame, stereo/dual/joint: 2 samples/frame [L, R]).
    // Returns encoded frame length in bytes, or 0 on error / insufficient out_cap.
    size_t encode_frame(const int16_t* pcm_interleaved, uint8_t* out, size_t out_cap);

private:
    void analyze_4(int ch, const int16_t* pcm, int stride, int32_t out_sb[16][8]);
    void analyze_8(int ch, const int16_t* pcm, int stride, int32_t out_sb[16][8]);

    SbcConfig cfg_{};
    bool      initialized_ = false;
    uint8_t   freq_idx_ = 2;
    uint8_t   blocks_idx_ = 3;
    size_t    frame_len_ = 0;

    // Polyphase analysis filterbank delay lines (up to 2 channels x 80 taps)
    int16_t   x_[2][80]{};
};

} // namespace bt
