// Bluetooth aptX & aptX HD Audio Codec (Fixed-Point) for krnl
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bt/profiles/aptx.h"

namespace bt {

namespace {

// Standard Bluetooth aptX 32-tap symmetric QMF polyphase coefficients (16 even taps; odd taps are reversed).
// Outer sum = 2965693 (~ 2^22 / sqrt(2)), Inner sum = 4194127 (~ 2^22).
constexpr int32_t kOuterCoeffs[16] = {
        730,     -413,    -9611,    43626,  -121026,   269973,  -585547,  2801966,
     697128,  -160481,    27611,     8478,   -10043,     3511,      688,     -897,
};

constexpr int32_t kInnerCoeffs[16] = {
       1033,     -584,   -13592,    61697,  -171156,   381799,  -828088,  3962579,
     985888,  -226954,    39048,    11990,   -14203,     4966,      973,    -1268,
};

// 64-entry Q15 lookup table for 2^(i / 64), i = 0..63 (pure integer exp2 for Jayant step size).
constexpr int32_t kExp2Q15[64] = {
    32768, 33125, 33486, 33850, 34219, 34591, 34968, 35349,
    35734, 36123, 36516, 36914, 37316, 37722, 38133, 38548,
    38968, 39392, 39821, 40255, 40693, 41136, 41584, 42037,
    42495, 42958, 43425, 43898, 44376, 44859, 45348, 45842,
    46341, 46846, 47356, 47871, 48393, 48920, 49452, 49991,
    50535, 51085, 51642, 52204, 52773, 53347, 53928, 54515,
    55109, 55709, 56316, 56929, 57549, 58176, 58809, 59449,
    60097, 60751, 61413, 62081, 62757, 63441, 64132, 64830,
};

// Subband bit allocations: {LL, LH, HL, HH}
constexpr uint8_t kAptxBits[4]   = {7u, 4u, 2u, 3u}; // 16 bits / channel
constexpr uint8_t kAptxHdBits[4] = {9u, 6u, 4u, 5u}; // 24 bits / channel

// Q12 log2 step-size limits per subband (min step = 16 in 24-bit domain -> 1/16 of 16-bit LSB)
constexpr int32_t kMinLogDelta = 4 * 4096;  // 2^4 = 16
constexpr int32_t kInitLogDelta = 9 * 4096; // 2^9 = 512

// Jayant step-size log2 adaptation increments (Q12) indexed by normalized magnitude bucket 0..7
constexpr int32_t kJayantLog8[8] = {
    -512, -256, -64, 128, 384, 768, 1280, 2048,
};

// Dedicated 2-bit Jayant adaptation (bucket 0 = inner, bucket 1 = outer)
constexpr int32_t kJayantLog2Bit[2] = {
    -640, 1536,
};

// Dedicated 3-bit Jayant adaptation (buckets 0..3)
constexpr int32_t kJayantLog3Bit[4] = {
    -576, -128, 512, 1664,
};

constexpr int32_t kClip24Min = -8388608;
constexpr int32_t kClip24Max =  8388607;

inline int32_t clip24(int32_t v) {
    if (v > kClip24Max) return kClip24Max;
    if (v < kClip24Min) return kClip24Min;
    return v;
}

inline int16_t clip16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return static_cast<int16_t>(v);
}

inline int32_t clamp32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

inline int32_t rshift64_clip24(int64_t val, int shift) {
    const int64_t rounded = (val + (int64_t{1} << (shift - 1))) >> shift;
    if (rounded > kClip24Max) return kClip24Max;
    if (rounded < kClip24Min) return kClip24Min;
    return static_cast<int32_t>(rounded);
}

inline int32_t sgn32(int32_t v) {
    if (v > 0) return 1;
    if (v < 0) return -1;
    return 0;
}

inline int32_t max_log_delta_for_bits(uint8_t bits) {
    // Allow half-range (2^(bits-1) * step) to cover full 24-bit swing (2^23)
    const int32_t max_shift = 24 - static_cast<int32_t>(bits);
    return max_shift * 4096;
}

inline int32_t step_from_log_delta(int32_t log_delta) {
    const int32_t ipart = log_delta >> 12;
    const int32_t fpart = (log_delta >> 6) & 63;
    const int64_t scaled = (static_cast<int64_t>(kExp2Q15[fpart]) << ipart) >> 15;
    return (scaled < 1) ? 1 : static_cast<int32_t>(scaled);
}

// --- 2-Stage 4-Band QMF Analysis & Synthesis ---

void qmf_analyze_pair(int32_t s0, int32_t s1,
                      int32_t delay_even[16], int32_t delay_odd[16],
                      const int32_t coeffs[16],
                      int32_t& out_lo, int32_t& out_hi) {
    for (int i = 15; i > 0; --i) {
        delay_even[i] = delay_even[i - 1];
        delay_odd[i]  = delay_odd[i - 1];
    }
    delay_even[0] = s0;
    delay_odd[0]  = s1;

    int64_t a = 0;
    int64_t b = 0;
    for (int i = 0; i < 16; ++i) {
        a += static_cast<int64_t>(delay_odd[i])  * coeffs[i];
        b += static_cast<int64_t>(delay_even[i]) * coeffs[15 - i];
    }

    out_lo = rshift64_clip24(a + b, 23);
    out_hi = rshift64_clip24(a - b, 23);
}

void qmf_analyze_channel(AptxQmfAnalysisState& st, const int32_t samples[4], int32_t subbands[4]) {
    int32_t lo0 = 0, hi0 = 0, lo1 = 0, hi1 = 0;
    qmf_analyze_pair(samples[0], samples[1], st.outer_even, st.outer_odd, kOuterCoeffs, lo0, hi0);
    qmf_analyze_pair(samples[2], samples[3], st.outer_even, st.outer_odd, kOuterCoeffs, lo1, hi1);

    qmf_analyze_pair(lo0, lo1, st.inner_lo_even, st.inner_lo_odd, kInnerCoeffs, subbands[0], subbands[1]);
    qmf_analyze_pair(hi0, hi1, st.inner_hi_even, st.inner_hi_odd, kInnerCoeffs, subbands[2], subbands[3]);
}

void qmf_synthesize_pair(int32_t in_lo, int32_t in_hi,
                         int32_t delay_u[16], int32_t delay_v[16],
                         const int32_t coeffs[16], int shift,
                         int32_t& out_s0, int32_t& out_s1) {
    const int32_t u = clip24(in_lo + in_hi);
    const int32_t v = clip24(in_lo - in_hi);

    for (int i = 15; i > 0; --i) {
        delay_u[i] = delay_u[i - 1];
        delay_v[i] = delay_v[i - 1];
    }
    delay_u[0] = u;
    delay_v[0] = v;

    int64_t acc_even = 0;
    int64_t acc_odd  = 0;
    for (int i = 0; i < 16; ++i) {
        acc_even += static_cast<int64_t>(delay_v[i]) * coeffs[i];
        acc_odd  += static_cast<int64_t>(delay_u[i]) * coeffs[15 - i];
    }

    out_s0 = rshift64_clip24(acc_even, shift);
    out_s1 = rshift64_clip24(acc_odd,  shift);
}

void qmf_synthesize_channel(AptxQmfSynthesisState& st, const int32_t subbands[4], int32_t samples[4]) {
    int32_t lo0 = 0, lo1 = 0, hi0 = 0, hi1 = 0;
    // Inner synthesis shift 22 preserves 1/sqrt(2) scale; outer shift 21 restores exact unity gain.
    qmf_synthesize_pair(subbands[0], subbands[1], st.inner_lo_u, st.inner_lo_v, kInnerCoeffs, 22, lo0, lo1);
    qmf_synthesize_pair(subbands[2], subbands[3], st.inner_hi_u, st.inner_hi_v, kInnerCoeffs, 22, hi0, hi1);

    qmf_synthesize_pair(lo0, hi0, st.outer_u, st.outer_v, kOuterCoeffs, 21, samples[0], samples[1]);
    qmf_synthesize_pair(lo1, hi1, st.outer_u, st.outer_v, kOuterCoeffs, 21, samples[2], samples[3]);
}

// --- ADPCM Subband Quantizer, Inverse Quantizer, Jayant Adaptation & 2-Pole/6-Zero ARMA Predictor ---

void reset_subband(AptxSubbandState& sb) {
    sb = AptxSubbandState{};
    sb.log_delta = kInitLogDelta;
}

struct QuantCandidate {
    int32_t q          = 0; // Primary quantized index in [-half, half - 1]
    int32_t q_alt      = 0; // Adjacent index (opposite LSB parity)
    int64_t err_delta  = 0; // Extra squared/abs error if q_alt is used for sync parity
};

QuantCandidate quantize_subband(const AptxSubbandState& sb, int32_t sample, uint8_t bits) {
    const int32_t half = int32_t{1} << (bits - 1);
    const int32_t step = step_from_log_delta(sb.log_delta);
    const int32_t diff = sample - sb.predicted;

    // Exact floor(diff / step) for mid-riser quantizer where level q represents (q + 0.5) * step
    int32_t q = 0;
    if (diff >= 0) {
        q = diff / step;
    } else {
        q = -((-diff - 1) / step) - 1;
    }
    q = clamp32(q, -half, half - 1);

    // Compute exact reconstruction center of q and pick the closer neighbor q_alt (which flips LSB!)
    const int64_t center = (static_cast<int64_t>(2 * q + 1) * step) >> 1;
    const int64_t err_q = static_cast<int64_t>(diff) - center;

    int32_t q_alt = q;
    if (err_q >= 0) {
        q_alt = (q < half - 1) ? (q + 1) : (q - 1);
    } else {
        q_alt = (q > -half) ? (q - 1) : (q + 1);
    }

    const int64_t center_alt = (static_cast<int64_t>(2 * q_alt + 1) * step) >> 1;
    const int64_t abs_err_q   = (err_q >= 0) ? err_q : -err_q;
    const int64_t err_alt_raw = static_cast<int64_t>(diff) - center_alt;
    const int64_t abs_err_alt = (err_alt_raw >= 0) ? err_alt_raw : -err_alt_raw;

    QuantCandidate c{};
    c.q = q;
    c.q_alt = q_alt;
    c.err_delta = (abs_err_alt > abs_err_q) ? (abs_err_alt - abs_err_q) : 0;
    return c;
}

// Runs inverse quantization, Jayant step-size adaptation, and 2-pole / 6-zero ARMA predictor update.
// Identical on encoder and decoder so both stay bit-synchronized.
int32_t inverse_quantize_and_update(AptxSubbandState& sb, int32_t q, uint8_t bits) {
    const int32_t step = step_from_log_delta(sb.log_delta);

    // 1. Mid-riser inverse quantization: dq = (q + 0.5) * step
    const int64_t dq64 = (static_cast<int64_t>(2 * q + 1) * step) >> 1;
    const int32_t dq = clip24(static_cast<int32_t>(dq64));

    // 2. Reconstructed subband sample
    const int32_t recon = clip24(sb.predicted + dq);

    // 3. Jayant step-size adaptation (multiplicative in linear domain = additive in Q12 log2 domain)
    const int32_t mag = (q >= 0) ? q : (-1 - q);
    int32_t delta_inc = 0;
    if (bits == 2u) {
        delta_inc = kJayantLog2Bit[mag & 1];
    } else if (bits == 3u) {
        delta_inc = kJayantLog3Bit[mag & 3];
    } else {
        const int32_t bucket = clamp32((mag * 8) >> (bits - 1), 0, 7);
        delta_inc = kJayantLog8[bucket];
    }
    // Slight leak toward kMinLogDelta (255/256) for transmission error resilience
    const int32_t leaked = sb.log_delta - ((sb.log_delta - kMinLogDelta) >> 8);
    sb.log_delta = clamp32(leaked + delta_inc, kMinLogDelta, max_log_delta_for_bits(bits));

    // 4. 6-zero MA predictor contribution before weight update
    int64_t pred_zero = 0;
    for (int i = 0; i < 6; ++i) {
        pred_zero += static_cast<int64_t>(sb.zero_weight[i]) * sb.prev_diff[i];
    }
    const int32_t zero_out = clip24(static_cast<int32_t>(pred_zero >> 15));

    // 5. Sign-LMS update of 6-zero MA weights
    const int32_t s_dq = sgn32(dq);
    for (int i = 0; i < 6; ++i) {
        const int32_t s_prev = sgn32(sb.prev_diff[i]);
        const int32_t w = sb.zero_weight[i] - (sb.zero_weight[i] >> 8) + 96 * s_dq * s_prev;
        sb.zero_weight[i] = clamp32(w, -16384, 16384);
    }
    for (int i = 5; i > 0; --i) {
        sb.prev_diff[i] = sb.prev_diff[i - 1];
    }
    sb.prev_diff[0] = dq;

    // 6. Sign-LMS update of 2-pole AR weights (strictly inside BIBO stability triangle)
    const int32_t p0 = clip24(dq + zero_out);
    const int32_t s_p0 = sgn32(p0);
    const int32_t s_p1 = sgn32(sb.prev_p[0]);
    const int32_t s_p2 = sgn32(sb.prev_p[1]);

    int32_t a2 = sb.pole_weight[1] - (sb.pole_weight[1] >> 7) + 96 * s_p0 * s_p2;
    a2 = clamp32(a2, -16384, 16384); // |a2| <= 0.5
    const int32_t a1_limit = 28672 - a2; // |a1| <= 0.875 - a2 < 1 - a2 (guaranteed stable)
    int32_t a1 = sb.pole_weight[0] - (sb.pole_weight[0] >> 8) + 160 * s_p0 * s_p1;
    a1 = clamp32(a1, -a1_limit, a1_limit);

    sb.pole_weight[0] = a1;
    sb.pole_weight[1] = a2;

    sb.prev_p[1] = sb.prev_p[0];
    sb.prev_p[0] = p0;

    sb.prev_recon[1] = sb.prev_recon[0];
    sb.prev_recon[0] = recon;

    // 7. Compute next sample prediction: pred_zero_next + pred_pole_next
    int64_t next_zero = 0;
    for (int i = 0; i < 6; ++i) {
        next_zero += static_cast<int64_t>(sb.zero_weight[i]) * sb.prev_diff[i];
    }
    const int64_t next_pole = static_cast<int64_t>(sb.pole_weight[0]) * sb.prev_recon[0] +
                              static_cast<int64_t>(sb.pole_weight[1]) * sb.prev_recon[1];
    sb.predicted = clip24(static_cast<int32_t>((next_zero + next_pole) >> 15));

    return recon;
}

inline int32_t sign_extend(uint32_t val, uint8_t bits) {
    const uint32_t sign_bit = uint32_t{1} << (bits - 1);
    const uint32_t mask = (uint32_t{1} << bits) - 1u;
    val &= mask;
    if ((val & sign_bit) != 0u) {
        return static_cast<int32_t>(val | ~mask);
    }
    return static_cast<int32_t>(val);
}

inline uint16_t pack_aptx_codeword(const int32_t q[4]) {
    const uint16_t ll = static_cast<uint16_t>(q[0] & 0x7F);
    const uint16_t lh = static_cast<uint16_t>(q[1] & 0x0F);
    const uint16_t hl = static_cast<uint16_t>(q[2] & 0x03);
    const uint16_t hh = static_cast<uint16_t>(q[3] & 0x07);
    return static_cast<uint16_t>(ll | (lh << 7) | (hl << 11) | (hh << 13));
}

inline void unpack_aptx_codeword(uint16_t cw, int32_t q[4]) {
    q[0] = sign_extend(cw & 0x7Fu, 7u);
    q[1] = sign_extend((cw >> 7) & 0x0Fu, 4u);
    q[2] = sign_extend((cw >> 11) & 0x03u, 2u);
    q[3] = sign_extend((cw >> 13) & 0x07u, 3u);
}

inline uint32_t pack_aptxhd_codeword(const int32_t q[4]) {
    const uint32_t ll = static_cast<uint32_t>(q[0] & 0x1FF);
    const uint32_t lh = static_cast<uint32_t>(q[1] & 0x3F);
    const uint32_t hl = static_cast<uint32_t>(q[2] & 0x0F);
    const uint32_t hh = static_cast<uint32_t>(q[3] & 0x1F);
    return ll | (lh << 9) | (hl << 15) | (hh << 19);
}

inline void unpack_aptxhd_codeword(uint32_t cw, int32_t q[4]) {
    q[0] = sign_extend(cw & 0x1FFu, 9u);
    q[1] = sign_extend((cw >> 9) & 0x3Fu, 6u);
    q[2] = sign_extend((cw >> 15) & 0x0Fu, 4u);
    q[3] = sign_extend((cw >> 19) & 0x1Fu, 5u);
}

} // namespace

// ============================================================================
// AptxEncoder
// ============================================================================

bool AptxEncoder::init(AptxVariant variant, uint32_t sample_rate) {
    if (sample_rate != 16000u && sample_rate != 32000u &&
        sample_rate != 44100u && sample_rate != 48000u) {
        return false;
    }
    variant_ = variant;
    sample_rate_ = sample_rate;
    initialized_ = true;
    reset();
    return true;
}

void AptxEncoder::reset() {
    sync_counter_ = 0;
    for (int ch = 0; ch < 2; ++ch) {
        qmf_[ch] = AptxQmfAnalysisState{};
        for (int s = 0; s < 4; ++s) {
            reset_subband(sb_[ch][s]);
        }
    }
}

size_t AptxEncoder::encode_block(const int16_t pcm_4stereo[8], uint8_t* out) {
    if (!initialized_ || !pcm_4stereo || !out) return 0u;

    const uint8_t* bits = (variant_ == AptxVariant::kAptxHd) ? kAptxHdBits : kAptxBits;

    int32_t subbands[2][4]{};
    QuantCandidate cand[2][4]{};
    int32_t q[2][4]{};

    // 1. 2-stage QMF analysis & initial ADPCM quantization for L and R
    for (int ch = 0; ch < 2; ++ch) {
        const int32_t pcm24[4] = {
            static_cast<int32_t>(pcm_4stereo[0 * 2 + ch]) * 256,
            static_cast<int32_t>(pcm_4stereo[1 * 2 + ch]) * 256,
            static_cast<int32_t>(pcm_4stereo[2 * 2 + ch]) * 256,
            static_cast<int32_t>(pcm_4stereo[3 * 2 + ch]) * 256,
        };
        qmf_analyze_channel(qmf_[ch], pcm24, subbands[ch]);
        for (int s = 0; s < 4; ++s) {
            cand[ch][s] = quantize_subband(sb_[ch][s], subbands[ch][s], bits[s]);
            q[ch][s] = cand[ch][s].q;
        }
    }

    // 2. Sync parity bit insertion (8-block sync cycle: target parity = 1 on block 7, 0 on blocks 0..6)
    int32_t parity = 0;
    for (int ch = 0; ch < 2; ++ch) {
        for (int s = 0; s < 4; ++s) {
            parity ^= (q[ch][s] & 1);
        }
    }
    const int32_t target_parity = (sync_counter_ == 7u) ? 1 : 0;
    sync_counter_ = static_cast<uint8_t>((sync_counter_ + 1u) & 7u);

    if (parity != target_parity) {
        int best_ch = 0;
        int best_s  = 0;
        int64_t best_cost = cand[0][0].err_delta;
        for (int ch = 0; ch < 2; ++ch) {
            for (int s = 0; s < 4; ++s) {
                if (cand[ch][s].err_delta < best_cost) {
                    best_cost = cand[ch][s].err_delta;
                    best_ch = ch;
                    best_s = s;
                }
            }
        }
        q[best_ch][best_s] = cand[best_ch][best_s].q_alt;
    }

    // 3. Inverse quantize, adapt step sizes, and update ARMA predictors on final transmitted q
    for (int ch = 0; ch < 2; ++ch) {
        for (int s = 0; s < 4; ++s) {
            (void)inverse_quantize_and_update(sb_[ch][s], q[ch][s], bits[s]);
        }
    }

    // 4. Pack big-endian codewords (L then R)
    if (variant_ == AptxVariant::kAptxHd) {
        const uint32_t cw_l = pack_aptxhd_codeword(q[0]);
        const uint32_t cw_r = pack_aptxhd_codeword(q[1]);
        out[0] = static_cast<uint8_t>((cw_l >> 16) & 0xFFu);
        out[1] = static_cast<uint8_t>((cw_l >> 8) & 0xFFu);
        out[2] = static_cast<uint8_t>(cw_l & 0xFFu);
        out[3] = static_cast<uint8_t>((cw_r >> 16) & 0xFFu);
        out[4] = static_cast<uint8_t>((cw_r >> 8) & 0xFFu);
        out[5] = static_cast<uint8_t>(cw_r & 0xFFu);
        return 6u;
    }

    const uint16_t cw_l = pack_aptx_codeword(q[0]);
    const uint16_t cw_r = pack_aptx_codeword(q[1]);
    out[0] = static_cast<uint8_t>((cw_l >> 8) & 0xFFu);
    out[1] = static_cast<uint8_t>(cw_l & 0xFFu);
    out[2] = static_cast<uint8_t>((cw_r >> 8) & 0xFFu);
    out[3] = static_cast<uint8_t>(cw_r & 0xFFu);
    return 4u;
}

size_t AptxEncoder::encode_samples(const int16_t* pcm, size_t num_frames, uint8_t* out, size_t out_cap) {
    if (!initialized_ || !pcm || !out) return 0u;
    const size_t bpb = bytes_per_block();
    const size_t num_blocks = num_frames / kFramesPerBlock;
    size_t written = 0;

    for (size_t b = 0; b < num_blocks; ++b) {
        if (written + bpb > out_cap) break;
        written += encode_block(pcm + b * 8u, out + written);
    }
    return written;
}

// ============================================================================
// AptxDecoder
// ============================================================================

bool AptxDecoder::init(AptxVariant variant) {
    variant_ = variant;
    initialized_ = true;
    reset();
    return true;
}

void AptxDecoder::reset() {
    for (int ch = 0; ch < 2; ++ch) {
        qmf_[ch] = AptxQmfSynthesisState{};
        for (int s = 0; s < 4; ++s) {
            reset_subband(sb_[ch][s]);
        }
    }
}

bool AptxDecoder::decode_block(const uint8_t* in, int16_t pcm_4stereo[8]) {
    if (!initialized_ || !in || !pcm_4stereo) return false;

    const uint8_t* bits = (variant_ == AptxVariant::kAptxHd) ? kAptxHdBits : kAptxBits;
    int32_t q[2][4]{};

    if (variant_ == AptxVariant::kAptxHd) {
        const uint32_t cw_l = (static_cast<uint32_t>(in[0]) << 16) |
                              (static_cast<uint32_t>(in[1]) << 8) |
                              static_cast<uint32_t>(in[2]);
        const uint32_t cw_r = (static_cast<uint32_t>(in[3]) << 16) |
                              (static_cast<uint32_t>(in[4]) << 8) |
                              static_cast<uint32_t>(in[5]);
        unpack_aptxhd_codeword(cw_l, q[0]);
        unpack_aptxhd_codeword(cw_r, q[1]);
    } else {
        const uint16_t cw_l = static_cast<uint16_t>((static_cast<uint16_t>(in[0]) << 8) | in[1]);
        const uint16_t cw_r = static_cast<uint16_t>((static_cast<uint16_t>(in[2]) << 8) | in[3]);
        unpack_aptx_codeword(cw_l, q[0]);
        unpack_aptx_codeword(cw_r, q[1]);
    }

    for (int ch = 0; ch < 2; ++ch) {
        int32_t recon_sb[4]{};
        for (int s = 0; s < 4; ++s) {
            recon_sb[s] = inverse_quantize_and_update(sb_[ch][s], q[ch][s], bits[s]);
        }
        int32_t pcm24[4]{};
        qmf_synthesize_channel(qmf_[ch], recon_sb, pcm24);
        for (int i = 0; i < 4; ++i) {
            pcm_4stereo[i * 2 + ch] = clip16((pcm24[i] + 128) >> 8);
        }
    }

    return true;
}

} // namespace bt
