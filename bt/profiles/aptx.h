// Bluetooth aptX & aptX HD Audio Codec (Fixed-Point) for krnl
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace bt {

enum class AptxVariant : uint8_t {
    kAptx   = 0, // Classic aptX: 16-bit codeword/ch -> 4 bytes per 4 stereo PCM frames
    kAptxHd = 1, // aptX HD:      24-bit codeword/ch -> 6 bytes per 4 stereo PCM frames
};

// Internal 2-stage 4-band QMF analysis filterbank state (1 channel)
struct AptxQmfAnalysisState {
    int32_t outer_even[16]{};
    int32_t outer_odd[16]{};
    int32_t inner_lo_even[16]{};
    int32_t inner_lo_odd[16]{};
    int32_t inner_hi_even[16]{};
    int32_t inner_hi_odd[16]{};
};

// Internal 2-stage 4-band QMF synthesis filterbank state (1 channel)
struct AptxQmfSynthesisState {
    int32_t inner_lo_u[16]{};
    int32_t inner_lo_v[16]{};
    int32_t inner_hi_u[16]{};
    int32_t inner_hi_v[16]{};
    int32_t outer_u[16]{};
    int32_t outer_v[16]{};
};

// Internal ADPCM subband state: Jayant step-size adaptation + 2-pole / 6-zero ARMA predictor
struct AptxSubbandState {
    int32_t log_delta       = 0;  // Q12 log2 step size
    int32_t predicted       = 0;  // Predicted subband sample (24-bit signed)
    int32_t prev_recon[2]{};      // Reconstructed samples r[n-1], r[n-2]
    int32_t prev_p[2]{};          // Pole partial signal p[n-1], p[n-2]
    int32_t pole_weight[2]{};     // 2-pole AR coefficients (Q15)
    int32_t prev_diff[6]{};       // Dequantized residuals d[n-1..n-6]
    int32_t zero_weight[6]{};     // 6-zero MA coefficients (Q15)
};

// Freestanding fixed-point integer Bluetooth aptX & aptX HD encoder (no FPU/SSE).
class AptxEncoder {
public:
    static constexpr size_t kFramesPerBlock = 4; // 4 stereo PCM frames (8 int16_t) per block

    AptxEncoder() = default;

    bool init(AptxVariant variant, uint32_t sample_rate = 44100);
    void reset();

    bool is_initialized() const { return initialized_; }
    AptxVariant variant() const { return variant_; }
    uint32_t sample_rate() const { return sample_rate_; }
    size_t bytes_per_block() const { return (variant_ == AptxVariant::kAptxHd) ? 6u : 4u; }

    // Encodes 4 interleaved stereo PCM frames (L0, R0, L1, R1, L2, R2, L3, R3)
    // into 4 bytes (aptX) or 6 bytes (aptX HD), big-endian L then R.
    // Returns bytes written (4 or 6), or 0 if uninitialized / null.
    size_t encode_block(const int16_t pcm_4stereo[8], uint8_t* out);

    // Encodes `num_frames` stereo PCM frames (truncating to multiples of 4 frames).
    // Returns total encoded bytes written to `out`.
    size_t encode_samples(const int16_t* pcm, size_t num_frames, uint8_t* out, size_t out_cap);

private:
    AptxVariant          variant_     = AptxVariant::kAptx;
    uint32_t             sample_rate_ = 44100;
    bool                 initialized_ = false;
    uint8_t              sync_counter_ = 0;

    AptxQmfAnalysisState qmf_[2]{};
    AptxSubbandState     sb_[2][4]{};
};

// Freestanding fixed-point integer Bluetooth aptX & aptX HD decoder (for round-trip verification).
class AptxDecoder {
public:
    static constexpr size_t kFramesPerBlock = 4;

    AptxDecoder() = default;

    bool init(AptxVariant variant);
    void reset();

    bool is_initialized() const { return initialized_; }
    AptxVariant variant() const { return variant_; }
    size_t bytes_per_block() const { return (variant_ == AptxVariant::kAptxHd) ? 6u : 4u; }

    // Decodes 1 aptX block (4 bytes) or aptX HD block (6 bytes) into 4 interleaved stereo PCM frames.
    bool decode_block(const uint8_t* in, int16_t pcm_4stereo[8]);

private:
    AptxVariant           variant_     = AptxVariant::kAptx;
    bool                  initialized_ = false;

    AptxQmfSynthesisState qmf_[2]{};
    AptxSubbandState      sb_[2][4]{};
};

} // namespace bt
